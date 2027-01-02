/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Events: EventTarget with its listeners, the Event interfaces (Event,
 * UIEvent, MouseEvent, CustomEvent; the keyboard's, the wheel's and the
 * focus's are in input.c), and dispatch along the tree.
 *
 * Dispatch follows the DOM standard's shape: the path from the target up
 * to the document and the window (not the window for a load event), the
 * capture phase down the path, the target, and the bubble phase up it for
 * an event that bubbles.  An event handler (onclick and the like,
 * handler.c) is one of its target's listeners, in the place it was first
 * set, and cancels the event when it returns false.  A microtask
 * checkpoint follows each listener when no script is running (an event the
 * page fires), and not inside a script's dispatchEvent.
 */

#include "bind/internal.h"
#include "bind/surface.h"
#include "base/os-time.h"

#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most nodes an event's path holds (the parser caps nesting well below this). */
#define EVENT_PATH_MAX		4096U

/* The room for the longest type bind_event_skip is asked about, and its NUL. */
#define EVENT_TYPE_MAX		32U

/* The closed-tree bits of an item of a path: a closed shadow root, and a slot of a closed tree that an assigned node reached. */
#define EVENT_PATH_CLOSED_ROOT	0x1
#define EVENT_PATH_CLOSED_SLOT	0x2

/* The listener kinds a phase invokes. */
#define EVENT_INVOKE_CAPTURE	0x1U
#define EVENT_INVOKE_BUBBLE	0x2U

/* The DOM's numbers of a mouse's Back and Forward buttons. */
#define EVENT_BUTTON_BACK	3
#define EVENT_BUTTON_FORWARD	4

/*
 * An event type, and the legacy type whose listeners its trusted event runs
 * on a target that has none of its own.
 */
struct event_legacy {
	const char *type;
	const char *legacy;
};

/* When the input whose events the thread fires was made, in the monotonic clock's microseconds (0: none waited). */
static PORTABLE_THREAD_LOCAL int64_t event_input_us;

static void event_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void listeners_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void listeners_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void listeners_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static void event_window_mark(struct bind_window *window, int activates, int touches);
static void event_window_press(struct bind_window *window, int button);
static int event_dispatch_run(struct vm_cover cover, struct bind_window *window, vm_value target, vm_value event_value, int counted, int *canceled);
static int event_plain_input(const struct bind_event *event);
static double event_input_stamp(struct bind_window *window, double now);
static double event_time_of(const struct bind_window *window, int64_t made_us, double now);
static int event_target_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct dom_element *event_popover_invoker(const struct bind_event *event, vm_value target);
static int event_popover_activate(struct dom_element *invoker);
static int event_image_clicked(struct dom_element *image, double client_x, double client_y);
static int event_button_call(struct dom_element *button, vm_value first, vm_value second);
static int event_add_listener(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_remove_listener(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_dispatch_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_construct_ui(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_construct_mouse(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_construct_custom(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_construct_error(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_error_message(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_error_filename(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_error_line(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_error_column(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_error_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_construct_message(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_construct_page_transition(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_page_transition_persisted(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_type(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_target(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_current_target(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_phase(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_composed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_composed_path(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_bubbles(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_cancelable(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_default_prevented(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_return_value_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_return_value_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_cancel_bubble_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_cancel_bubble_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_is_trusted(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_define_is_trusted(struct bind_window *window, struct vm_object *object);
static int event_time_stamp(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_prevent_default(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_stop_propagation(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_stop_immediate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static double event_place(const struct bind_event *event, double place);
static double event_offset_place(const struct bind_event *event, double place);
static int event_client_x(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_client_y(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_offset(struct vm_realm *realm, vm_value this_value, int vertical, vm_value *result);
static int event_offset_x(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_offset_y(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_buttons(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_page_x(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_page_y(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_related_target(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_layer(struct vm_realm *realm, vm_value this_value, int vertical, vm_value *result);
static int event_layer_x(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_layer_y(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_crossing(struct vm_realm *realm, vm_value this_value, int to, vm_value *result);
static int event_from_element(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_to_element(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_button(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_init(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_init_ui(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_init_custom(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_init_mouse(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_ui_detail(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_view(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_source_capabilities(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_which(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_screen_x(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_screen_y(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_movement_x(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_movement_y(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_detail(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_message_data(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_message_origin(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_message_last_id(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_message_source(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_message_ports(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int event_ports_of_init(struct vm_realm *realm, vm_value given, vm_value *ports);

#if VM_HEAP_NEW
/* Shared native bodies match the vm_native cell and object prefix layout. */
_Static_assert(offsetof(struct bind_listeners, cell) == offsetof(struct vm_native, cell), "bind_listeners begins with vm_native cell");
_Static_assert(offsetof(struct bind_listeners, native_object) == offsetof(struct vm_native, object), "bind_listeners native_object matches vm_native object");
_Static_assert(offsetof(struct bind_event, cell) == offsetof(struct vm_native, cell), "bind_event begins with vm_native cell");
_Static_assert(offsetof(struct bind_event, native_object) == offsetof(struct vm_native, object), "bind_event native_object matches vm_native object");

/* The shared native body class of an event's state, which refers to its type, targets and detail. */
static const struct vm_native_class event_class = {
	{ "event", event_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/* The shared native body class of a target's listeners, which refer to their types and callbacks and own their array. */
static const struct vm_native_class listeners_class = {
	{ "event-listeners", listeners_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	listeners_finalize_native,
	NULL,
	0U
};
#else
/* The state of an event, which refers to its type, targets and detail. */
static const struct vm_cell_type event_type_cell = { "event", event_trace, NULL, VM_CELL_FIXED };

/* The listeners of a target, which refer to their types and callbacks and own their array. */
static const struct vm_cell_type listeners_type = { "event-listeners", listeners_trace, listeners_finalize, VM_CELL_PRETENURE };
#endif

/*
 * The operations of EventTarget.  The table is constant for the life of
 * the program.
 */
static const struct bind_operation event_target_operations[] = {
	{ "addEventListener", 2, event_add_listener },
	{ "removeEventListener", 2, event_remove_listener },
	{ "dispatchEvent", 1, event_dispatch_method },
	{ NULL, 0, NULL }
};

/*
 * The EventTarget interface (new EventTarget() makes a target of its
 * own).
 */
const struct bind_interface bind_event_target_interface = {
	"EventTarget", BIND_NO_PARENT, 0, event_target_construct, NULL, event_target_operations, NULL
};

/*
 * The attributes of Event.  The table is constant for the life of the
 * program.
 */
static const struct bind_attribute event_attributes[] = {
	{ "type", event_type, NULL },
	{ "target", event_target, NULL },
	{ "srcElement", event_target, NULL },
	{ "currentTarget", event_current_target, NULL },
	{ "eventPhase", event_phase, NULL },
	{ "bubbles", event_bubbles, NULL },
	{ "cancelable", event_cancelable, NULL },
	{ "composed", event_composed, NULL },
	{ "defaultPrevented", event_default_prevented, NULL },
	{ "timeStamp", event_time_stamp, NULL },
	{ "returnValue", event_return_value_get, event_return_value_set },
	{ "cancelBubble", event_cancel_bubble_get, event_cancel_bubble_set },
	{ NULL, NULL, NULL }
};

/*
 * The operations of Event.  The table is constant for the life of the
 * program.
 */
static const struct bind_operation event_operations[] = {
	{ "initEvent", 1, event_init },
	{ "preventDefault", 0, event_prevent_default },
	{ "stopPropagation", 0, event_stop_propagation },
	{ "stopImmediatePropagation", 0, event_stop_immediate },
	{ "composedPath", 0, event_composed_path },
	{ NULL, 0, NULL }
};

/*
 * The constants of Event: the phases.  The table is constant for the life
 * of the program.
 */
static const struct bind_constant event_constants[] = {
	{ "NONE", BIND_PHASE_NONE },
	{ "CAPTURING_PHASE", BIND_PHASE_CAPTURING },
	{ "AT_TARGET", BIND_PHASE_AT_TARGET },
	{ "BUBBLING_PHASE", BIND_PHASE_BUBBLING },
	{ NULL, 0 }
};

/*
 * The Event interface.
 */
const struct bind_interface bind_event_interface = {
	"Event", BIND_NO_PARENT, 1, event_construct, event_attributes, event_operations, event_constants
};

/* Read-only UI data is stored on the traced event state, not in wrapper expandos. */
static const struct bind_attribute ui_event_attributes[] = {
	{ "view", event_view, NULL },
	{ "detail", event_ui_detail, NULL },
	{ "sourceCapabilities", event_source_capabilities, NULL },
	{ "which", event_which, NULL },
	{ NULL, NULL, NULL }
};

/* The legacy UI initializer reuses the existing event dispatch state. */
static const struct bind_operation ui_event_operations[] = {
	{ "initUIEvent", 1, event_init_ui },
	{ NULL, 0, NULL }
};

/* The UIEvent prototype contributes the legacy initializer and UI data views. */
const struct bind_interface bind_ui_event_interface = {
	"UIEvent", BIND_EVENT, 1, event_construct_ui, ui_event_attributes, ui_event_operations, NULL
};

/*
 * The attributes of MouseEvent.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute mouse_event_attributes[] = {
	{ "clientX", event_client_x, NULL },
	{ "clientY", event_client_y, NULL },
	{ "x", event_client_x, NULL },
	{ "y", event_client_y, NULL },
	{ "pageX", event_page_x, NULL },
	{ "pageY", event_page_y, NULL },
	{ "offsetX", event_offset_x, NULL },
	{ "offsetY", event_offset_y, NULL },
	{ "button", event_button, NULL },
	{ "screenX", event_screen_x, NULL },
	{ "screenY", event_screen_y, NULL },
	{ "movementX", event_movement_x, NULL },
	{ "movementY", event_movement_y, NULL },
	{ "relatedTarget", event_related_target, NULL },
	{ "layerX", event_layer_x, NULL },
	{ "layerY", event_layer_y, NULL },
	{ "fromElement", event_from_element, NULL },
	{ "toElement", event_to_element, NULL },
	{ "buttons", event_buttons, NULL },
	{ "shiftKey", bind_event_shift_key, NULL },
	{ "ctrlKey", bind_event_ctrl_key, NULL },
	{ "altKey", bind_event_alt_key, NULL },
	{ "metaKey", bind_event_meta_key, NULL },
	{ NULL, NULL, NULL }
};

/* The legacy pointer initializer of MouseEvent. */
static const struct bind_operation mouse_event_operations[] = {
	{ "getModifierState", 1, bind_mouse_get_modifier_state },
	{ "initMouseEvent", 1, event_init_mouse },
	{ NULL, 0, NULL }
};

/*
 * The MouseEvent interface.
 */
const struct bind_interface bind_mouse_event_interface = {
	"MouseEvent", BIND_UI_EVENT, 1, event_construct_mouse, mouse_event_attributes, mouse_event_operations, NULL
};

/*
 * The attributes of CustomEvent.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute custom_event_attributes[] = {
	{ "detail", event_detail, NULL },
	{ NULL, NULL, NULL }
};

/* The legacy initializer of CustomEvent. */
static const struct bind_operation custom_event_operations[] = {
	{ "initCustomEvent", 1, event_init_custom },
	{ NULL, 0, NULL }
};

/*
 * The CustomEvent interface.
 */
const struct bind_interface bind_custom_event_interface = {
	"CustomEvent", BIND_EVENT, 1, event_construct_custom, custom_event_attributes, custom_event_operations, NULL
};

/*
 * The attributes of MessageEvent.  data shares the event state's generic
 * detail slot; the remaining values are kept separately because pages use
 * them to distinguish messages from different browsing contexts.
 */
static const struct bind_attribute message_event_attributes[] = {
	{ "data", event_message_data, NULL },
	{ "origin", event_message_origin, NULL },
	{ "lastEventId", event_message_last_id, NULL },
	{ "source", event_message_source, NULL },
	{ "ports", event_message_ports, NULL },
	{ NULL, NULL, NULL }
};

/* The MessageEvent interface. */
const struct bind_interface bind_message_event_interface = {
	"MessageEvent", BIND_EVENT, 1, event_construct_message, message_event_attributes, NULL, NULL
};

/* ErrorEvent exposes immutable native state rather than script-owned expandos. */
static const struct bind_attribute error_event_attributes[] = {
	{ "message", event_error_message, NULL },
	{ "filename", event_error_filename, NULL },
	{ "lineno", event_error_line, NULL },
	{ "colno", event_error_column, NULL },
	{ "error", event_error_value, NULL },
	{ NULL, NULL, NULL }
};

/* The native ErrorEvent prototype inherits the ordinary Event interface. */
const struct bind_interface bind_error_event_interface = {
	"ErrorEvent", BIND_EVENT, 1, event_construct_error, error_event_attributes, NULL, NULL
};

/* PageTransitionEvent exposes its persisted flag as native state. */
static const struct bind_attribute page_transition_event_attributes[] = {
	{ "persisted", event_page_transition_persisted, NULL },
	{ NULL, NULL, NULL }
};

/* The PageTransitionEvent interface. */
const struct bind_interface bind_page_transition_event_interface = {
	"PageTransitionEvent", BIND_EVENT, 1, event_construct_page_transition, page_transition_event_attributes, NULL, NULL
};

/* The event types with a legacy type.  The table is constant for the life of the program and ends with a NULL type. */
static const struct event_legacy event_legacy_types[] = {
	{ "wheel", "mousewheel" },
	{ "transitionend", "webkitTransitionEnd" },
	{ "animationstart", "webkitAnimationStart" },
	{ "animationiteration", "webkitAnimationIteration" },
	{ "animationend", "webkitAnimationEnd" },
	{ NULL, NULL }
};

/* Helpers not referenced by constant initializers follow the file-scope tables. */
static int event_this(struct vm_realm *realm, vm_value this_value, struct bind_event **event);
static int event_listener_options(struct vm_realm *realm, vm_value options, int *capture, int *once, int *passive);
static int event_listener_capture(struct vm_realm *realm, vm_value options, int *capture);
static int event_listener_signal(struct vm_realm *realm, vm_value options, struct bind_abort **signal);
static int event_signal_held(const struct bind_listeners *listeners, const struct bind_abort *signal);
static int event_hears(const struct bind_listeners *listeners, const struct vm_string *type, int capture_only);
static int event_heard(struct bind_window *window, struct dom_node *target, struct vm_string *type, struct vm_string *handler, int plain);
static int event_error_this(struct vm_realm *realm, vm_value receiver, struct bind_event **event);
static int event_is_ui(int interface);
static int event_ui_this(struct vm_realm *realm, vm_value this_value, struct bind_event **event);
static int event_take_ui_init(struct vm_realm *realm, vm_value init, struct bind_event *event);
static int event_stops_at_disabled(const struct bind_event *event);
static int event_build_path(struct bind_window *window, vm_value target, const struct bind_event *event, struct vm_object *path, int *empty);
static int event_retargets(struct bind_window *window, vm_value target, const struct bind_event *event, const struct vm_object *path, struct vm_object *targets, struct vm_object *relateds);
static int event_closed_bits(struct bind_window *window, const struct vm_object *path, struct vm_object **closed);
static int event_path_closed(const struct bind_event *event, uint32_t index);
static int event_form_stops(const struct bind_event *event, vm_value current);
static int event_invoke(struct vm_cover cover, struct bind_window *window, vm_value current, vm_value event_value, int phase, unsigned kinds);
static int event_legacy_type(struct bind_window *window, vm_value current, const struct bind_event *event, struct vm_string **type);
static int event_call_listener(struct vm_cover cover, struct bind_window *window, vm_value callback, struct vm_realm *incumbent, vm_value current, vm_value event_value, int legacy_error, vm_value *returned);
static int event_is_window_error(struct bind_window *window, vm_value current, const struct bind_event *event, int handler);
static int event_fire_covered(struct vm_cover cover, struct bind_window *window, struct dom_node *target, int interface, const char *type, unsigned flags, const struct bind_mouse *mouse, vm_value related, int *canceled);

/*
 * Reports the state of the event an Event object stands for, or NULL
 * when the value is not an Event.
 */
struct bind_event *
bind_event_of(
	vm_value value)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;

	/* Only an object can be an event. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return NULL;

	/* A platform object whose cell is an event's state. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM)
		return NULL;
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return NULL;
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &event_class.cell)
		return NULL;
#else
	if (cell->type != &event_type_cell)
		return NULL;
#endif

	/* The state. */
	return (struct bind_event *)cell;
}

/* Gives an event its own isTrusted accessor: enumerable, not configurable, and shared by every event of the window. */
static int
event_define_is_trusted(
	struct bind_window *window,
	struct vm_object *object)
{
	struct vm_heap *heap;
	struct vm_cell *object_root;
	vm_value key;
	int status;

	/* The wrapper stays alive while its property is added. */
	heap = window->realm->heap;
	object_root = &vm_object_now(object)->cell;
	status = vm_heap_add_root(heap, &object_root);
	if (status != 0)
		return status;
	key = vm_key_from_ascii(heap, "isTrusted");
	status = ENOMEM;
	if (key != VM_VALUE_EMPTY)
		status = vm_object_define(heap, object, key, vm_value_cell(window->event_is_trusted), VM_PROPERTY_ACCESSOR | VM_PROPERTY_ENUMERABLE);
	vm_heap_remove_root(heap, &object_root);
	return status;
}

/*
 * Makes the accessor of isTrusted that every event of the window has as
 * its own property ([LegacyUnforgeable]), in place of one on Event's
 * prototype.
 */
int
bind_event_install(
	struct bind_window *window)
{
	struct vm_function *getter;
	struct vm_accessor *accessor;
	int status;

	/* The getter, named as the getter of an attribute is. */
	status = js_builtin_function(window->realm, "get isTrusted", 0, event_is_trusted, NULL, &getter);
	if (status != 0)
		return status;

	/* The pair, without a setter. */
	accessor = vm_accessor_create(window->realm->heap, vm_value_cell(getter), VM_VALUE_UNDEFINED);
	if (accessor == NULL)
		return ENOMEM;

	/* Succeeded: the window holds the pair for the events it makes. */
	window->event_is_trusted = &accessor->cell;
	return 0;
}

/*
 * Makes an event of an interface (BIND_EVENT or one derived from it) with
 * a type: its state, not dispatched, and its object.
 */
int
bind_event_create(
	struct bind_window *window,
	int interface,
	struct vm_string *type,
	vm_value *value,
	struct bind_event **event)
{
	struct bind_event *state;
	vm_value object;
	struct vm_cell *state_root;
	uint32_t slot;
	size_t mark;
	int status;

	/* The state, zeroed: no flags, no phase. */
#if VM_HEAP_NEW
	state = (struct bind_event *)vm_native_new(window->realm->heap, &event_class, sizeof(*state));
#else
	state = vm_heap_alloc(window->realm->heap, &event_type_cell, sizeof(*state));
#endif
	if (state == NULL)
		return ENOMEM;
	state->type = type;
	state->target = VM_VALUE_NULL;
	state->current_target = VM_VALUE_NULL;
	state->detail = VM_VALUE_NULL;

	/* A missing ErrorEventInit.error is undefined, including factory-created state. */
	if (interface == BIND_ERROR_EVENT)
		state->detail = VM_VALUE_UNDEFINED;

	/* Initialize the remaining native references before publishing the wrapper. */
	state->view = VM_VALUE_NULL;
	state->submitter = VM_VALUE_NULL;
	state->related = VM_VALUE_NULL;
	state->coalesced = VM_VALUE_UNDEFINED;
	state->target_range = NULL;
	state->target_root = NULL;
	for (slot = 0; slot < BIND_EVENT_SURFACE_SLOTS; slot++)
		state->surface_value[slot] = VM_VALUE_UNDEFINED;
	state->path = NULL;
	state->path_closed = NULL;
	state->interface = interface;
	state->initialized = 1;

	/* UI-derived events start with numerical detail while custom payloads keep null. */
	if (interface == BIND_UI_EVENT ||
	    interface == BIND_MOUSE_EVENT ||
	    interface == BIND_KEYBOARD_EVENT ||
	    interface == BIND_FOCUS_EVENT ||
	    interface == BIND_WHEEL_EVENT ||
	    interface == BIND_POINTER_EVENT)
		state->detail = vm_value_int32(0);

	/* Other message and dispatch references begin empty. */
	state->source = VM_VALUE_NULL;
	state->ports = VM_VALUE_NULL;
	state->time_stamp = bind_window_current_time(window);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &object);

	/* The object with the interface's prototype. */
	state_root = &state->cell;
	status = vm_heap_add_root(window->realm->heap, &state_root);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	object = vm_value_cell(vm_object_create(window->realm->heap, window->prototypes[interface]));
	if (object == VM_VALUE_EMPTY) {
		vm_heap_remove_root(window->realm->heap, &state_root);
		return vm_pin_return(window->realm->heap, mark, ENOMEM);
	}

	/* The wrapper now owns the event state through its internal slot. */
	vm_object_of(object)->kind = VM_KIND_PLATFORM;
#if VM_HEAP_NEW
	vm_write(window->realm->heap, vm_object_of(object), &vm_object_of(object)->internal, vm_value_cell(state));
#else
	vm_object_of(object)->internal = vm_value_cell(state);
#endif

	/* isTrusted is the event's own property, which a script cannot redefine or remove. */
	if (window->event_is_trusted != NULL) {
		status = event_define_is_trusted(window, vm_object_of(object));
		if (status != 0) {
			vm_heap_remove_root(window->realm->heap, &state_root);
			return vm_pin_return(window->realm->heap, mark, status);
		}
	}
	vm_heap_remove_root(window->realm->heap, &state_root);

	/* Succeeded: the event is made. */
	*value = object;
	*event = state;
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Hides a shown popover whose popover attribute says another kind now, or is gone. */
int
bind_popover_changed(
	struct dom_element *element)
{
	int status;

	/* The prelude knows the kind it was shown as. */
	status = event_button_call(element, VM_VALUE_FALSE, VM_VALUE_UNDEFINED);
	if (status != 0)
		return status;

	/* Succeeded: the popover is hidden, or stays. */
	return 0;
}

/*
 * Finds the button a click at a target activates for its popover: the
 * nearest HTML button or input in the path of the event (the target alone
 * when it does not bubble).  NULL for none, and for an event that is no click.
 */
static struct dom_element *
event_popover_invoker(
	const struct bind_event *event,
	vm_value target)
{
	struct dom_element *element;
	struct dom_node *node;
	struct dom_node *walk;

	if (event == NULL || !bind_event_is_mouse(event->interface) || !vm_string_equal_ascii(event->type, "click"))
		return NULL;
	node = bind_node_of(target);
	for (walk = node; walk != NULL; walk = dom_event_parent(walk, node, event->composed)) {
		element = (struct dom_element *)walk;
		if (walk->type == DOM_ELEMENT && element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_BUTTON || element->tag == DOM_TAG_INPUT))
			return element;
		if (!event->bubbles)
			break;
	}
	return NULL;
}

/*
 * Shows or hides the popover a button names, or gives a button's commandfor
 * element its command, after a click that was not canceled.  The caller keeps
 * the button alive.
 */
static int
event_popover_activate(
	struct dom_element *invoker)
{
	int popover;
	int command;
	int status;

	/* The listeners may have taken the button away. */
	if (!dom_is_connected(&invoker->node))
		return 0;

	/* A popovertarget names a popover, and a button's commandfor an element for its command. */
	popover = 0;
	if (dom_attribute_ascii(invoker, "popovertarget") != NULL)
		popover = 1;
	command = 0;
	if (invoker->tag == DOM_TAG_BUTTON && dom_attribute_ascii(invoker, "commandfor") != NULL)
		command = 1;
	if (!popover && !command)
		return 0;

	/* The prelude acts on the popover. */
	status = event_button_call(invoker, VM_VALUE_NULL, VM_VALUE_UNDEFINED);
	if (status != 0)
		return status;

	/* Succeeded: the popover is shown or hidden. */
	return 0;
}

/*
 * Tells the prelude where an image button was clicked, after a click that
 * was not canceled: what a form it submits sends of it.  The place is from
 * the button's padding edge, in whole pixels; a click with no place of its
 * own (a key's, or click()'s) is at the origin.  The caller keeps the button
 * alive.
 */
static int
event_image_clicked(
	struct dom_element *image,
	double client_x,
	double client_y)
{
	struct bind_window *window;
	double origin_x;
	double origin_y;
	int placed;
	int status;

	/* The listeners may have taken its document out of its window. */
	window = image->node.document->view;
	if (window == NULL)
		return 0;

	/* From where its padding box starts, the transforms around it undone. */
	placed = 0;
	if (client_x != 0.0 || client_y != 0.0)
		placed = bind_element_padding_origin(window, image, &origin_x, &origin_y);
	if (placed) {
		bind_element_layout_point(window, image, &client_x, &client_y);
		client_x -= origin_x;
		client_y -= origin_y;
	}

	/* The prelude keeps it for the form's entries. */
	status = event_button_call(image, vm_value_number(round(client_x)), vm_value_number(round(client_y)));
	if (status != 0)
		return status;

	/* Succeeded: the place is told. */
	return 0;
}

/*
 * Calls the prelude's function that submits forms with no form, a clicked
 * button and two values (null: the button's popover; false: button is a
 * popover whose attribute changed; else the place an image button was clicked
 * at).  The caller keeps the button alive.
 */
static int
event_button_call(
	struct dom_element *button,
	vm_value first,
	vm_value second)
{
	struct bind_window *window;
	struct vm_heap *heap;
	struct vm_cell *root;
	vm_value arguments[4];
	vm_value returned;
	size_t mark;
	size_t slot;
	int status;

	/* The listeners may have taken its document out of its window. */
	window = button->node.document->view;
	if (window == NULL || window->submit_form == NULL)
		return 0;

	/* The window is freed with a managed realm, which a listener of the popover's events can cut off. */
	heap = window->realm->heap;
	root = NULL;
	if (window->realm->managed)
		root = &window->realm->cell;
	status = vm_heap_add_root(heap, &root);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	for (slot = 0; slot < 4U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(heap, arguments, 4U);
	vm_pin_local(heap, &returned);

	/* A script's exception is the console's, not an error of the click. */
	arguments[0] = VM_VALUE_NULL;
	arguments[2] = first;
	arguments[3] = second;
	status = bind_wrap(window, &button->node, &arguments[1]);
	if (status == 0)
		status = vm_call(window->realm, vm_value_cell(window->submit_form), VM_VALUE_UNDEFINED, arguments, 4, &returned);
	if (status == VM_THROWN) {
		bind_report_exception(window, window->realm->exception);
		window->realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}
	vm_heap_remove_root(heap, &root);

	/* Gives the slots back. */
	vm_pin_leave(heap, mark);

	return status;
}

/*
 * Dispatches an event at a target (a node's object, the window, or an
 * EventTarget of its own); *canceled says whether a listener canceled it.
 * A click that is not canceled then gives an image button its place and
 * activates its button's popover, whatever stopped the event on its way.
 */
int
bind_dispatch(
	struct bind_window *window,
	vm_value target,
	vm_value event_value,
	int *canceled)
{
	return bind_dispatch_covered(VM_COVER_NONE, window, target, event_value, canceled);
}

int
bind_dispatch_covered(
	struct vm_cover cover,
	struct bind_window *window,
	vm_value target,
	vm_value event_value,
	int *canceled)
{
	const struct bind_event *event;
	struct dom_element *invoker;
	struct vm_heap *heap;
	void *unit;
	double client_x;
	double client_y;
	int counted;
	int plain;
	int status;

	/* performance.eventCounts counts what the browser fires (an input only when it is an InputEvent). */
	event = bind_event_of(event_value);
	counted = -1;
	if (event != NULL && event->trusted) {
		plain = event_plain_input(event);
		if (!plain)
			counted = bind_performance_count_event(window, event->type);
	}

	/* The button a click activates, chosen before the listeners run and kept through them, and where the click is. */
	heap = window->realm->heap;
	client_x = 0.0;
	client_y = 0.0;
	invoker = event_popover_invoker(event, target);
	if (invoker != NULL) {
		client_x = event->mouse.client_x;
		client_y = event->mouse.client_y;
		status = vm_heap_add_root(heap, (struct vm_cell **)&invoker);
		if (status != 0)
			return status;
	}

	/* The dispatch is a unit of work of its own, unless it runs inside one. */
	unit = bind_unit_begin(window, 0);
	status = event_dispatch_run(cover, window, target, event_value, counted, canceled);
	if (status == 0 && invoker != NULL && !*canceled && invoker->tag == DOM_TAG_INPUT && dom_input_type(invoker) == DOM_INPUT_IMAGE)
		status = event_image_clicked(invoker, client_x, client_y);
	if (status == 0 && invoker != NULL && !*canceled)
		status = event_popover_activate(invoker);
	bind_unit_end(unit);
	if (invoker != NULL)
		vm_heap_remove_root(heap, (struct vm_cell **)&invoker);

	/* Reports how the dispatch ended. */
	if (status != 0)
		return status;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/*
 * Tells whether an event is an input that is not an InputEvent (a checkbox's, a range's, a select's or a file
 * chooser's): Event Timing and performance.eventCounts measure only the InputEvents of that name, as Chromium does.
 */
static int
event_plain_input(
	const struct bind_event *event)
{
	const struct surface_interface *interface;
	int named;
	int differs;

	/* Another type is not one. */
	named = vm_string_equal_ascii(event->type, "input");
	if (!named)
		return 0;

	/* An event of no interface of the surface table is a plain Event (or one of the engine's own), not an InputEvent. */
	if (event->surface_interface == 0U)
		return 1;
	interface = bind_surface_entry(event->surface_interface - 1U);
	if (interface == NULL)
		return 1;
	differs = strcmp(interface->name, "InputEvent");

	/* Succeeded: whether its interface is another one. */
	return differs != 0;
}

/* Tells whether the item of a path is a target of the event: the first, or one whose target differs from the one below it (a host). */
static int
event_item_is_target(
	const struct vm_object *targets,
	uint32_t index)
{
	/* The caller may have an array that was replaced. */
	targets = vm_const_object_now(targets);

	/* The first item is one, and each that differs from the one before it. */
	return index == 0 || !vm_same_object(vm_object_elements(targets)[index], vm_object_elements(targets)[index - 1U]);
}

/* Dispatches an event (bind_dispatch), inside its unit. */
static int
event_dispatch_run(
	struct vm_cover cover,
	struct bind_window *window,
	vm_value target,
	vm_value event_value,
	int counted,
	int *canceled)
{
	struct bind_event *event;
	double processing_start;
	uint64_t interaction;
	uint64_t released_interaction;
	uint32_t held;
	uint32_t released;
	vm_value path;
	vm_value targets;
	vm_value relateds;
	struct vm_object *closed;
	struct vm_cell *roots[6];
	struct dom_node *last_target;
	struct dom_node *last_related;
	vm_value first_target;
	vm_value first_related;
	uint32_t index;
	uint32_t last;
	unsigned root_index;
	int at_target;
	int empty;
	int stopped;
	struct vm_object *made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_argument(window->realm->heap, &event_value);
	vm_pin_local(window->realm->heap, &first_related);
	vm_pin_local(window->realm->heap, &first_target);
	vm_pin_local(window->realm->heap, &path);
	vm_pin_local(window->realm->heap, &relateds);
	vm_pin_argument(window->realm->heap, &target);
	vm_pin_local(window->realm->heap, &targets);

	/* The event, and what it names before the dispatch (the relatedTarget is retained: the dispatch replaces it). */
	event = bind_event_of(event_value);
	first_related = event->related;

	/* Retain target, event and the detached path through arbitrary listener-triggered GC. */
	roots[0] = vm_value_as_cell(target);
	roots[1] = vm_value_as_cell(event_value);
	roots[2] = NULL;
	roots[3] = NULL;
	roots[4] = NULL;
	roots[5] = vm_value_is_cell(first_related) ? vm_value_as_cell(first_related) : NULL;
	for (root_index = 0; root_index < 6U; root_index++) {
		status = vm_heap_add_root(window->realm->heap, &roots[root_index]);
		if (status != 0) {
			/* Failed registration unwinds only slots which this dispatch actually owns. */
			for (index = 0; index < root_index; index++)
				vm_heap_remove_root(window->realm->heap, &roots[index]);
			return vm_pin_return(window->realm->heap, mark, status);
		}
	}

	/*
	 * The event is being dispatched at the target.  A stop a script set before
	 * it holds through it (the flags are cleared when the dispatch ends).
	 */
	*canceled = 0;
	event->dispatching = 1;
	event->target = target;
	if (event->target_override != VM_VALUE_EMPTY)
		event->target = event->target_override;
	vm_heap_barrier_value(window->realm->heap, &event->cell, event->target);
	first_target = event->target;

	/* The path from the target up, and the target and relatedTarget each of its items sees. */
	path = VM_VALUE_EMPTY;
	targets = VM_VALUE_EMPTY;
	relateds = VM_VALUE_EMPTY;
	empty = 0;
	status = bind_array_create(window->realm, &made);
	if (status == 0)
		path = vm_value_cell(made);
	if (status == 0) {
		roots[2] = vm_value_as_cell(path);
		status = bind_array_create(window->realm, &made);
		if (status == 0)
			targets = vm_value_cell(made);
	}
	if (status == 0) {
		roots[3] = vm_value_as_cell(targets);
		status = bind_array_create(window->realm, &made);
		if (status == 0)
			relateds = vm_value_cell(made);
	}
	if (status == 0) {
		roots[4] = vm_value_as_cell(relateds);
		status = event_build_path(window, target, event, vm_object_of(path), &empty);
	}
	if (status == 0)
		status = event_retargets(window, target, event, vm_object_of(path), vm_object_of(targets), vm_object_of(relateds));
	if (status == 0 && !empty) {
		/* The bits come back in a local: the call allocates, so the store and its barrier follow it. */
		status = event_closed_bits(window, vm_object_of(path), &closed);
		event->path_closed = closed;
		vm_heap_barrier(window->realm->heap, &event->cell, closed);
	}
	if (status == 0 && !empty) {
		event->path = vm_object_of(path);
		vm_heap_barrier(window->realm->heap, &event->cell, vm_object_of(path));
	}

	/*
	 * Event Timing: the interaction of a counted event is decided before its listeners run (which may decide a held
	 * pointerdown's), then when they start.
	 */
	processing_start = 0.0;
	interaction = 0U;
	held = 0U;
	if (status == 0 && counted >= 0) {
		interaction = bind_interaction_event(window, counted, event, &held, &released, &released_interaction);
		if (released != 0U)
			bind_performance_event_released(window, released, released_interaction);
		processing_start = bind_window_current_time(window);
	}

	/* The capture phase, from the top down; the target and a host are at their target. */
	index = 0;
	if (status == 0 && !empty)
		index = vm_object_now(vm_object_of(path))->length;
	for (;
	     status == 0 && index > 0;
	     index--) {
		at_target = event_item_is_target(vm_object_of(targets), index - 1U);
		event->target = vm_object_elements(vm_object_now(vm_object_of(targets)))[index - 1U];
		event->related = vm_object_elements(vm_object_now(vm_object_of(relateds)))[index - 1U];
		vm_heap_barrier_value(window->realm->heap, &event->cell, event->target);
		vm_heap_barrier_value(window->realm->heap, &event->cell, event->related);
		status = event_invoke(cover, window, vm_object_elements(vm_object_now(vm_object_of(path)))[index - 1U], event_value, at_target ? BIND_PHASE_AT_TARGET : BIND_PHASE_CAPTURING, EVENT_INVOKE_CAPTURE);
	}

	/* The bubble phase, from the target up: its handler and the others, and for an event that bubbles, those above. */
	for (index = 0; status == 0 && !empty && index < vm_object_now(vm_object_of(path))->length; index++) {
		at_target = event_item_is_target(vm_object_of(targets), index);
		if (!at_target && !event->bubbles)
			continue;
		event->target = vm_object_elements(vm_object_now(vm_object_of(targets)))[index];
		event->related = vm_object_elements(vm_object_now(vm_object_of(relateds)))[index];
		vm_heap_barrier_value(window->realm->heap, &event->cell, event->target);
		vm_heap_barrier_value(window->realm->heap, &event->cell, event->related);

		/* A form lets no submit or reset of what is inside it through: neither its own listeners nor those above hear it. */
		stopped = 0;
		if (!at_target)
			stopped = event_form_stops(event, vm_object_elements(vm_object_now(vm_object_of(path)))[index]);
		if (stopped)
			event->stop = 1;
		status = event_invoke(cover, window, vm_object_elements(vm_object_now(vm_object_of(path)))[index], event_value, at_target ? BIND_PHASE_AT_TARGET : BIND_PHASE_BUBBLING, EVENT_INVOKE_BUBBLE);
	}

	/* The dispatch is over: no phase, no current target, no path. */
	event->dispatching = 0;
	event->path = NULL;
	event->path_closed = NULL;
	event->phase = BIND_PHASE_NONE;
	event->current_target = VM_VALUE_NULL;
	event->stop = 0;
	event->stop_immediate = 0;

	/* A failed dispatch leaves the event as it was; one with no path names no target (its relatedTarget stays). */
	if (status != 0) {
		event->target = first_target;
		event->related = first_related;
		vm_heap_barrier_value(window->realm->heap, &event->cell, first_target);
		vm_heap_barrier_value(window->realm->heap, &event->cell, first_related);
	} else if (empty) {
		event->target = VM_VALUE_NULL;
		event->related = first_related;
		vm_heap_barrier_value(window->realm->heap, &event->cell, first_related);
	} else {
		/* The outermost target decides: the event no longer names a node of a shadow tree it left. */
		last = 0;
		for (index = 1; index < vm_object_now(vm_object_of(path))->length; index++) {
			if (event_item_is_target(vm_object_of(targets), index))
				last = index;
		}
		last_target = bind_node_of(vm_object_elements(vm_object_now(vm_object_of(targets)))[last]);
		last_related = bind_node_of(vm_object_elements(vm_object_now(vm_object_of(relateds)))[last]);
		if ((last_target != NULL && dom_shadow_of(dom_tree_root(last_target)) != NULL) ||
		    (last_related != NULL && dom_shadow_of(dom_tree_root(last_related)) != NULL)) {
			event->target = VM_VALUE_NULL;
			event->related = VM_VALUE_NULL;
		}
	}

	/* A counted event waits for the next rendering update to become an entry. */
	if (status == 0 && counted >= 0)
		bind_performance_event_dispatched(window, counted, event, processing_start, interaction, held);

	/* Every path/event root is removed after dispatch state is reset, including failures. */
	for (root_index = 0; root_index < 6U; root_index++)
		vm_heap_remove_root(window->realm->heap, &roots[root_index]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: whether it was canceled is reported. */
	*canceled = event->canceled;
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Tells whether the window has a listener or a handler of an event type. */
int
bind_window_listens(
	struct bind_window *window,
	const char *type)
{
	struct bind_listeners *listeners;
	const struct bind_listener *listener;
	vm_value global;
	size_t index;
	int same;
	int status;

	/* The window's listeners, when it has any. */
	global = vm_value_cell(window->realm->global);
	status = bind_listeners_of(window, global, 0, &listeners);
	if (status != 0 || listeners == NULL)
		return 0;

	/* A handler set to null is kept inactive and does not count. */
	for (index = 0; index < listeners->count; index++) {
		listener = &listeners->items[index];
		if (listener->inactive)
			continue;
		same = vm_string_equal_ascii(listener->type, type);
		if (same)
			return 1;
	}

	/* Succeeded: nothing would hear the event. */
	return 0;
}

/*
 * Finds the listeners of an event target, making the empty set when
 * create is set and there is none; *listeners is NULL for a target without
 * any.  Returns EINVAL for a value that is not an event target.
 */
int
bind_listeners_of(
	struct bind_window *window,
	vm_value target,
	int create,
	struct bind_listeners **listeners)
{
	struct dom_node *node;
	struct vm_object *object;
	struct vm_cell *cell;
	struct vm_cell **slot;
#if VM_HEAP_NEW
	struct vm_native *native;
#endif
	vm_value global;
	int is_object;
	int is_cell;

	/* A node keeps its listeners, and so does the window. */
	*listeners = NULL;
	slot = NULL;
	node = bind_node_of(target);
	global = vm_value_cell(window->realm->global);
	if (node != NULL) {
		slot = &node->listeners;
	} else if (vm_same_object(target, global)) {
		slot = &window->listeners;
	}

	/* An EventTarget of its own is a platform object whose cell is the listeners. */
	is_object = vm_value_is_object(target);
	if (slot == NULL && is_object) {
		object = vm_object_of(target);
		is_cell = vm_value_is_cell(object->internal);
		if (object->kind == VM_KIND_PLATFORM && is_cell) {
			cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
			if (cell->type == &listeners_class.cell) {
				*listeners = (struct bind_listeners *)cell;
				return 0;
			}
#else
			if (cell->type == &listeners_type) {
				*listeners = (struct bind_listeners *)cell;
				return 0;
			}
#endif
		}
	}

	/* Anything else is not an event target. */
	if (slot == NULL)
		return EINVAL;

	/* A target without listeners gets an empty set when one is wanted. */
	if (*slot == NULL && create) {
#if VM_HEAP_NEW
		native = vm_native_new(window->realm->heap, &listeners_class, sizeof(struct bind_listeners));
		if (native == NULL)
			return ENOMEM;
		*slot = &native->cell;
#else
		*slot = vm_heap_alloc(window->realm->heap, &listeners_type, sizeof(struct bind_listeners));
		if (*slot == NULL)
			return ENOMEM;
#endif
		if (node != NULL)
			dom_node_barrier(node, *slot);
	}

	/* Succeeded: the listeners (or NULL) are found. */
	*listeners = (struct bind_listeners *)*slot;
	return 0;
}

/*
 * Finds a node's listeners without a window, making the empty set when
 * create is set and there is none; *listeners is NULL for a node without any.
 */
int
bind_node_listeners(
	struct dom_node *node,
	int create,
	struct bind_listeners **listeners)
{
#if VM_HEAP_NEW
	struct vm_native *native;
#endif

	/* A node without listeners gets an empty set in its document's heap when one is wanted. */
	if (node->listeners == NULL && create) {
#if VM_HEAP_NEW
		native = vm_native_new(node->document->heap, &listeners_class, sizeof(struct bind_listeners));
		if (native == NULL)
			return ENOMEM;
		node->listeners = &native->cell;
#else
		node->listeners = vm_heap_alloc(node->document->heap, &listeners_type, sizeof(struct bind_listeners));
		if (node->listeners == NULL)
			return ENOMEM;
#endif
		dom_node_barrier(node, node->listeners);
	}

	/* Succeeded: the listeners (or NULL) are found. */
	*listeners = (struct bind_listeners *)node->listeners;
	return 0;
}

/*
 * Adds a listener to a target's listeners at a position (the count for
 * the end), the listeners from there on moving up one place.
 */
int
bind_listeners_add(
	struct vm_heap *heap,
	struct bind_listeners *listeners,
	const struct bind_listener *listener,
	size_t position)
{
	struct bind_listener *items;
	size_t capacity;
	int held;
	int error;

	/* The array grows when it is full. */
	if (listeners->count == listeners->capacity) {
		capacity = listeners->capacity * 2U;
		if (capacity < 4U)
			capacity = 4U;
		items = realloc(listeners->items, capacity * sizeof(*items));
		if (items == NULL)
			return ENOMEM;
		listeners->items = items;
		listeners->capacity = capacity;
	}

	/* The signal of the listener records the set, once, before the listener is in it. */
	if (listener->signal != NULL) {
		held = event_signal_held(listeners, listener->signal);
		if (!held) {
			error = bind_abort_watch(heap, listener->signal, listeners);
			if (error != 0)
				return error;
		}
	}

	/* The listener at its position, the ones after it moved up one place. */
	if (position > listeners->count)
		position = listeners->count;
	memmove(&listeners->items[position + 1U], &listeners->items[position], (listeners->count - position) * sizeof(listeners->items[0]));
	listeners->items[position] = *listener;
	/* Stamps this entry with a fresh sequence so an active dispatch recognizes re-added listeners. */
	listeners->items[position].sequence = listeners->next_sequence;
	listeners->next_sequence++;
	bind_listener_barrier(heap, listeners, listener);
	listeners->count++;

	/* A signal listened to may have to be kept by the signals it follows. */
	if (listeners->abort != NULL)
		bind_abort_listened(heap, listeners->abort);

	/* Succeeded: the target has one listener more. */
	return 0;
}

/*
 * The write barrier after a listener's values were stored in a target's
 * listeners (with no allocation since): its type, callback and source text
 * (its incumbent realm is never young).
 */
void
bind_listener_barrier(
	struct vm_heap *heap,
	struct bind_listeners *listeners,
	const struct bind_listener *listener)
{
	/* Each value the listener refers to. */
	vm_heap_barrier(heap, &listeners->cell, listener->type);
	vm_heap_barrier_value(heap, &listeners->cell, listener->callback);
	vm_heap_barrier(heap, &listeners->cell, listener->source);
	vm_heap_barrier(heap, &listeners->cell, listener->incumbent);
	vm_heap_barrier(heap, &listeners->cell, listener->signal);
}

/* Takes the listener at an index off a target's listeners. */
void
bind_listeners_remove(
	struct bind_listeners *listeners,
	size_t index)
{
	struct bind_abort *signal;
	int held;

	/* The listeners after it move down one place. */
	signal = listeners->items[index].signal;
	memmove(&listeners->items[index], &listeners->items[index + 1U], (listeners->count - index - 1U) * sizeof(listeners->items[0]));
	listeners->count--;

	/* A signal whose last listener went from the set forgets the set. */
	if (signal != NULL) {
		held = event_signal_held(listeners, signal);
		if (!held)
			bind_abort_unwatch(signal, listeners);
	}
}

/*
 * Takes every listener off a target's listeners.
 */
void
bind_listeners_clear(
	struct bind_listeners *listeners)
{
	/* Each from the end, so that its signal forgets the set. */
	while (listeners->count > 0)
		bind_listeners_remove(listeners, listeners->count - 1U);
}

/*
 * Finds a listener by its type, callback, capture flag and whether it is
 * an event handler; nonzero when found.
 */
int
bind_listeners_find(
	const struct bind_listeners *listeners,
	const struct vm_string *type,
	vm_value callback,
	int capture,
	int handler,
	size_t *index)
{
	const struct bind_listener *listener;
	size_t item;

	/* Compares each listener. */
	for (item = 0; item < listeners->count; item++) {
		listener = &listeners->items[item];
		if (listener->type != type)
			continue;
		if (!vm_same_object(listener->callback, callback))
			continue;
		if (listener->capture != capture)
			continue;
		if (listener->handler != handler)
			continue;
		*index = item;
		return 1;
	}

	/* No such listener. */
	return 0;
}

/*
 * Finds a target's event handler listener for a type; nonzero when
 * found.
 */
int
bind_listeners_find_handler(
	const struct bind_listeners *listeners,
	const struct vm_string *type,
	size_t *index)
{
	size_t item;

	/* The listener marked as the type's handler. */
	for (item = 0; item < listeners->count; item++) {
		if (!listeners->items[item].handler)
			continue;
		if (listeners->items[item].type != type)
			continue;
		*index = item;
		return 1;
	}

	/* The target has no handler for the type. */
	return 0;
}

/*
 * Tells whether a list of listeners has one that may cancel a wheel: a wheel
 * or legacy mousewheel listener that is not passive (a handler whose text is
 * not compiled yet is one).
 */
static int
event_wheel_cancels(
	const struct bind_listeners *listeners)
{
	const struct bind_listener *listener;
	size_t index;

	/* Each wheel listener that is alive and not passive. */
	for (index = 0; index < listeners->count; index++) {
		listener = &listeners->items[index];
		if (listener->inactive || listener->passive == 1)
			continue;
		if (listener->callback == VM_VALUE_NULL && !(listener->handler && listener->source != NULL))
			continue;
		if (vm_string_equal_ascii(listener->type, "wheel") || vm_string_equal_ascii(listener->type, "mousewheel"))
			return 1;
	}

	/* No listener can cancel it. */
	return 0;
}

/*
 * Tells whether the page may cancel a wheel turned over a node: a listener
 * on its path (a shadow tree's host is on it) or the window's that is not
 * passive, or a handler content attribute on the path that is no listener
 * yet (the parser set it: its listener will not be passive).
 */
int
bind_wheel_held(
	struct bind_window *window,
	struct dom_node *target)
{
	struct bind_listeners *listeners;
	struct dom_node *node;
	struct dom_node *parent;
	struct vm_string *type;
	struct vm_string *name;
	struct vm_string *legacy_type;
	struct vm_string *legacy_name;
	uint32_t length;
	int status;

	/* The type and its handler attribute's name, and the legacy mousewheel's that a trusted wheel may run instead. */
	type = vm_atom_from_ascii(window->realm->heap, "wheel");
	name = vm_atom_from_ascii(window->realm->heap, "onwheel");
	legacy_type = vm_atom_from_ascii(window->realm->heap, "mousewheel");
	legacy_name = vm_atom_from_ascii(window->realm->heap, "onmousewheel");

	/* The node and its ancestors, nearest first, up to the document. */
	node = target;
	for (length = 0; node != NULL && length < EVENT_PATH_MAX; length++) {
		listeners = NULL;
		status = bind_node_listeners(node, 0, &listeners);
		if (status != 0)
			listeners = NULL;
		if (listeners != NULL && event_wheel_cancels(listeners))
			return 1;
		if (type != NULL && name != NULL && bind_handler_attribute_pending(node, listeners, type, name))
			return 1;
		if (legacy_type != NULL && legacy_name != NULL && bind_handler_attribute_pending(node, listeners, legacy_type, legacy_name))
			return 1;
		parent = dom_event_parent(node, target, 1);
		if (parent == NULL)
			break;
		node = parent;
	}

	/* Above the document is the window. */
	if (node != NULL && node->type == DOM_DOCUMENT && window->listeners != NULL) {
		if (event_wheel_cancels((const struct bind_listeners *)window->listeners))
			return 1;
	}

	/* Nothing can cancel it. */
	return 0;
}

/* Tells whether a list of listeners has a live one of a type (a handler set to null is none), of the capture phase alone with capture_only. */
static int
event_hears(
	const struct bind_listeners *listeners,
	const struct vm_string *type,
	int capture_only)
{
	const struct bind_listener *listener;
	size_t index;
	int same;

	/* Each listener that is alive. */
	for (index = 0; index < listeners->count; index++) {
		listener = &listeners->items[index];
		if (listener->inactive)
			continue;
		if (listener->callback == VM_VALUE_NULL && !(listener->handler && listener->source != NULL))
			continue;
		if (capture_only && !listener->capture)
			continue;
		same = vm_string_equal(listener->type, type);
		if (same)
			return 1;
	}

	/* None hears it. */
	return 0;
}

/*
 * Tells whether an event of a type fired at a node would be heard: by a
 * listener on its path (a shadow tree's host is on it) or the window's, or
 * by a handler content attribute (handler is its name) on the path that is
 * no listener yet.  An event that is plain neither bubbles nor leaves its
 * tree: above the node only the capture phase's listeners hear it.  A path
 * that cannot be read is taken as hearing it.
 */
static int
event_heard(
	struct bind_window *window,
	struct dom_node *target,
	struct vm_string *type,
	struct vm_string *handler,
	int plain)
{
	struct bind_listeners *listeners;
	struct dom_node *node;
	struct dom_node *parent;
	uint32_t length;
	int capture_only;
	int pending;
	int heard;
	int status;

	/* The node and its ancestors, nearest first, up to the document. */
	node = target;
	for (length = 0; node != NULL && length < EVENT_PATH_MAX; length++) {
		listeners = NULL;
		status = bind_node_listeners(node, 0, &listeners);
		if (status != 0)
			return 1;
		capture_only = plain && node != target;
		if (listeners != NULL) {
			heard = event_hears(listeners, type, capture_only);
			if (heard)
				return 1;
		}
		pending = !capture_only && bind_handler_attribute_pending(node, listeners, type, handler);
		if (pending)
			return 1;
		parent = dom_event_parent(node, target, 1);
		if (parent == NULL)
			break;
		node = parent;
	}

	/* Above the document is the window, except for a load event. */
	if (node != NULL && node->type == DOM_DOCUMENT && window->listeners != NULL && !vm_string_equal_ascii(type, "load")) {
		heard = event_hears((const struct bind_listeners *)window->listeners, type, plain);
		if (heard)
			return 1;
	}

	/* Nobody hears it. */
	return 0;
}

/*
 * Tells whether anybody listens to a type of event on the way from a node to
 * its window: a listener, or a handler attribute.  Without the memory to
 * tell, somebody does.
 */
int
bind_event_wanted(
	struct bind_window *window,
	struct dom_node *target,
	const char *type)
{
	struct vm_string *name;
	struct vm_string *handler;
	char attribute[EVENT_TYPE_MAX + 2U];
	int heard;

	/* The type and its handler attribute's name. */
	snprintf(attribute, sizeof(attribute), "on%s", type);
	name = vm_atom_from_ascii(window->realm->heap, type);
	handler = vm_atom_from_ascii(window->realm->heap, attribute);
	if (name == NULL || handler == NULL)
		return 1;

	/* The way. */
	heard = event_heard(window, target, name, handler, 0);
	return heard;
}

/*
 * Tells whether an event the browser is about to fire at a node can be left
 * unmade because nobody would hear it.  An event left out is counted in
 * performance.eventCounts, as one that is dispatched is.
 *
 * It does not see a handler attribute of the body whose handler is the
 * window's (onblur, onscroll, ...) and is no listener yet, so it is not for
 * the types of those, but for load and error at an element, which the
 * window's handlers do not get: it is asked about the events of an edit, and
 * the load and error events of a sheet's element.
 */
int
bind_event_skip(
	struct bind_window *window,
	struct dom_node *target,
	const char *type)
{
	struct vm_string *name;
	struct vm_string *handler;
	char attribute[EVENT_TYPE_MAX + 2U];
	int plain;
	int heard;

	/* The type and its handler attribute's name; without them the event is made to be safe. */
	snprintf(attribute, sizeof(attribute), "on%s", type);
	name = vm_atom_from_ascii(window->realm->heap, type);
	handler = vm_atom_from_ascii(window->realm->heap, attribute);
	if (name == NULL || handler == NULL)
		return 0;

	/* One somebody hears is made (a load or error event the browser fires at a node neither bubbles nor is composed). */
	plain = strcmp(type, "load") == 0 || strcmp(type, "error") == 0;
	heard = event_heard(window, target, name, handler, plain);
	if (heard)
		return 0;

	/* It counts as fired. */
	(void)bind_performance_count_event(window, name);
	return 1;
}

/*
 * Tells whether a listener of a type on a node is passive when it does not
 * say (the DOM's default passive value): a touchstart, touchmove, wheel or
 * mousewheel listener of a document, or of its document element or body.
 */
int
bind_node_default_passive(
	const struct dom_node *node,
	const struct vm_string *type)
{
	const struct dom_node *parent;
	int body;

	/* Only the types that may block a scroll. */
	if (!vm_string_equal_ascii(type, "wheel") && !vm_string_equal_ascii(type, "mousewheel") &&
	    !vm_string_equal_ascii(type, "touchstart") && !vm_string_equal_ascii(type, "touchmove"))
		return 0;

	/* A document, its document element, or the body (or frameset) of an HTML document element. */
	if (node == NULL)
		return 0;
	if (node->type == DOM_DOCUMENT)
		return 1;
	if (node->type != DOM_ELEMENT)
		return 0;
	parent = node->parent;
	if (parent == NULL)
		return 0;
	if (parent->type == DOM_DOCUMENT)
		return 1;
	body = dom_element_is(node, DOM_NS_HTML, DOM_TAG_BODY) || dom_element_is(node, DOM_NS_HTML, DOM_TAG_FRAMESET);
	return body && dom_element_is(parent, DOM_NS_HTML, DOM_TAG_HTML) && parent->parent != NULL && parent->parent->type == DOM_DOCUMENT;
}

/* The same for a target of the window's realm: the window's own listeners of those types are passive too. */
int
bind_default_passive(
	struct bind_window *window,
	vm_value target,
	const struct vm_string *type)
{
	if (vm_same_object(target, vm_value_cell(window->realm->global)))
		return vm_string_equal_ascii(type, "wheel") || vm_string_equal_ascii(type, "mousewheel") ||
		    vm_string_equal_ascii(type, "touchstart") || vm_string_equal_ascii(type, "touchmove");
	return bind_node_default_passive(bind_node_of(target), type);
}

/*
 * Fires a trusted event of a type at a node, or at the window for NULL
 * (the page's load events and the like).
 */
int
bind_fire_event(
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	unsigned flags,
	int *canceled)
{
	return bind_fire_event_covered(VM_COVER_NONE, window, target, type, flags, canceled);
}

int
bind_fire_event_covered(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	unsigned flags,
	int *canceled)
{
	int unloads;
	int status;

	/* A plain Event; while beforeunload or unload is dispatched, the document ignores document.open. */
	unloads = target == NULL && (strcmp(type, "beforeunload") == 0 || strcmp(type, "unload") == 0);
	if (unloads)
		window->unload_depth++;
	status = event_fire_covered(cover, window, target, BIND_EVENT, type, flags, NULL, VM_VALUE_NULL, canceled);
	if (unloads)
		window->unload_depth--;
	if (status != 0)
		return status;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/*
 * Fires a window's pageshow or pagehide (with the document as its
 * target, as load has): an event whose persisted says whether the page is
 * shown again from, or put in, the cache of pages kept for the history.
 */
int
bind_fire_page_transition(
	struct bind_window *window,
	const char *type,
	int persisted)
{
	return bind_fire_page_transition_covered(VM_COVER_NONE, window, type, persisted);
}

int
bind_fire_page_transition_covered(
	struct vm_cover cover,
	struct bind_window *window,
	const char *type,
	int persisted)
{
	struct bind_event *event;
	vm_value event_value;
	vm_value target_value;
	int canceled;
	int unloads;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &event_value);
	vm_pin_local(window->realm->heap, &target_value);

	/* The event and its target. */
	status = bind_event_prepare(window, NULL, BIND_PAGE_TRANSITION_EVENT, type, BIND_EVENT_DOCUMENT | BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE, &event_value, &target_value, &event);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Its persisted flag. */
	event->persisted = persisted;

	/* The dispatch; while pagehide is dispatched, kept or not, the document ignores document.open. */
	unloads = strcmp(type, "pagehide") == 0;
	if (unloads)
		window->unload_depth++;
	status = bind_dispatch_covered(cover, window, target_value, event_value, &canceled);
	if (unloads)
		window->unload_depth--;
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the event is dispatched. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Records a user's activation of a window: it and each ancestor of this agent have now had one (sticky activation).
 */
void
bind_window_activate(
	struct bind_window *window)
{
	/* The activation, and the history's touch with it. */
	event_window_mark(window, 1, 1);
}

/* Records the activation alone: a press that does not count as the user touching the document. */
void
bind_window_activate_untouched(
	struct bind_window *window)
{
	/* The activation only. */
	event_window_mark(window, 1, 0);
}

/* Tells whether the document's response asked for it to load at its top. */
int
bind_window_loads_at_top(
	const struct bind_window *window)
{
	return window != NULL && window->load_at_top;
}

/* Says whether the document's response asked for it to load at its top. */
void
bind_window_set_load_at_top(
	struct bind_window *window,
	int load_at_top)
{
	window->load_at_top = load_at_top != 0;
}

/*
 * Records that the user touched a window's document: it and each ancestor of this agent have now been touched.
 */
void
bind_window_history_touch(
	struct bind_window *window)
{
	/* The touch only. */
	event_window_mark(window, 0, 1);
}

/* Tells whether the user touched the window's document or a frame in it. */
int
bind_window_history_touched(
	const struct bind_window *window)
{
	/* What bind_window_history_touch recorded. */
	return window->history_touched;
}

/* Tells whether a mouse button's press is the user touching the document: the Back and Forward buttons are not. */
int
bind_button_touches_history(
	int button)
{
	/* The program's history takes those two itself. */
	return button != EVENT_BUTTON_BACK && button != EVENT_BUTTON_FORWARD;
}

/* Records a mouse button's press on a window: an activation, and the history's touch but for the history's own buttons. */
static void
event_window_press(
	struct bind_window *window,
	int button)
{
	int touches;

	/* The history's own buttons leave the document untouched. */
	touches = bind_button_touches_history(button);
	event_window_mark(window, 1, touches);
}

/* Marks a window, then each ancestor of it this agent holds, with a user's activation (activates) and with the history's touch (touches). */
static void
event_window_mark(
	struct bind_window *window,
	int activates,
	int touches)
{
	struct bind_window *parent;
	uint64_t now;
	int depth;
	int status;

	/* Marks this window and each same-agent ancestor up to the outermost window this agent holds. */
	now = wb_os_monotonic_ns();
	for (depth = 0; depth <= 64; depth++) {
		/* The press or the key is the user's activation of this window. */
		if (activates) {
			window->activated = 1;
			window->activation_ns = now;
		}

		/* It is also a touch of this window's history. */
		if (touches)
			window->history_touched = 1;

		/* The outermost window has been marked. */
		if (window->parent_global == NULL)
			break;

		/* Resolves the parent window within this agent. */
		status = bind_window_of_global(window->realm, vm_value_cell(window->parent_global), &parent);
		if (status != 0)
			break;

		/* Stops if the parent is absent or cycles back to this window. */
		if (parent == NULL || parent == window)
			break;
		window = parent;
	}

	/*
	 * The outermost window of a frame's agent hands an activation to the view, for the top-level window to hear.  The
	 * same-agent parents inside that frame are marked above; an iframe of the top-level window's agent that holds a frame
	 * of another agent is not.  A touch of the history alone is not handed on.
	 */
	if (activates && window->remote_framed && window->host.remote != NULL && window->host.remote->activation != NULL) {
		window->host.remote->activation(window->host.remote_context,
						BIND_REMOTE_ACTIVATION_GIVE,
						now,
						NULL,
						NULL);
	}
}

/* How long a user's activation lasts, in nanoseconds (Chromium's five seconds). */
#define EVENT_ACTIVATION_NS	5000000000ULL

/*
 * Tells whether a window has ever had a user's activation (sticky activation),
 * including one given by a frame of another agent to the view's top-level window
 * while the window's page is shown.
 */
int
bind_window_activated(
	struct bind_window *window)
{
	uint64_t given;
	uint64_t used;

	/* A missing window has had no activation. */
	if (window == NULL)
		return 0;

	/* Accepts activation already recorded on this window or its same-agent descendants. */
	if (window->activated)
		return 1;

	/*
	 * Only the view's top-level window hears frames of other agents; a frame of another agent marks itself and its
	 * same-agent parents, and an iframe of the top-level window's agent that holds such a frame is not marked.
	 */
	if (window->parent_global != NULL || window->remote_framed)
		return 0;

	/* Stops when no shared remote activation hook is attached. */
	if (window->host.remote == NULL || window->host.remote->activation == NULL)
		return 0;

	/* Reads the shared activation timestamp and takes only one given since this page was shown. */
	given = 0U;
	used = 0U;
	window->host.remote->activation(window->host.remote_context,
					BIND_REMOTE_ACTIVATION_READ,
					0U,
					&given,
					&used);
	if (window->activation_since_ns != 0U && given > window->activation_since_ns)
		return 1;

	/* Reports that no user activation has been recorded for this window. */
	return 0;
}

/*
 * Tells a top-level window that its page is shown (shown nonzero), from when on it hears the activations of frames of
 * other agents, or put away.
 */
void
bind_window_activation_hear(
	struct bind_window *window,
	int shown)
{
	int activated;

	/* A page without a window hears nothing. */
	if (window == NULL)
		return;

	/* What the frames of other agents give from now on is this page's. */
	if (shown) {
		window->activation_since_ns = wb_os_monotonic_ns();
		return;
	}

	/* A page put away keeps, for when it is shown again, that it has had a user's activation. */
	activated = bind_window_activated(window);
	if (activated)
		window->activated = 1;

	/* It hears no more of them. */
	window->activation_since_ns = 0U;
}

/*
 * Tells whether a window has transient activation: a user's activation in the last few seconds that no new window
 * has used up since.  With consume, one that it has is used up in the windows of this view; of windows that ask at
 * once, one gets it.
 */
int
bind_window_activation_take(
	struct bind_window *window,
	int consume)
{
	struct bind_window *root;
	struct bind_window *parent;
	uint64_t activation;
	uint64_t used;
	uint64_t shared_given;
	uint64_t shared_used;
	uint64_t now;
	uint64_t used_at;
	int depth;
	int status;
	int taken;

	/* Finds the outermost window this agent holds, which keeps when the tree's activation was last used. */
	root = window;
	for (depth = 0; depth < 64 && root->parent_global != NULL; depth++) {
		/* Resolves the parent window within this agent. */
		status = bind_window_of_global(root->realm, vm_value_cell(root->parent_global), &parent);
		if (status != 0)
			break;

		/* Stops if the parent is absent or cycles back to this window. */
		if (parent == NULL || parent == root)
			break;

		/* Steps up to the parent window. */
		root = parent;
	}

	/* Reads any activation or consumption shared across the view's agents. */
	shared_given = 0U;
	shared_used = 0U;
	if (root->host.remote != NULL && root->host.remote->activation != NULL) {
		root->host.remote->activation(root->host.remote_context,
					      BIND_REMOTE_ACTIVATION_READ,
					      0U,
					      &shared_given,
					      &shared_used);
	}

	/* Picks the latest consumption timestamp across this agent and the view. */
	used = root->activation_used_ns;
	if (shared_used > used)
		used = shared_used;

	/*
	 * Picks this window's latest activation timestamp.  Only the view's top-level window hears frames of other agents
	 * (an iframe of its agent that holds such a frame does not), and only activations given since its page was shown.
	 */
	activation = window->activation_ns;
	if (window->parent_global == NULL && !window->remote_framed && window->activation_since_ns != 0U) {
		if (shared_given > window->activation_since_ns && shared_given > activation)
			activation = shared_given;
	}

	/* Refuses when no activation has been recorded. */
	now = wb_os_monotonic_ns();
	if (activation == 0U)
		return 0;

	/* Refuses when the transient activation window has expired. */
	if (now > activation && now - activation > EVENT_ACTIVATION_NS)
		return 0;

	/* Refuses when a consumption has already used up this activation. */
	if (activation <= used)
		return 0;

	/* Consumes the activation in this agent and across the view's agents when requested. */
	if (consume) {
		/* Ensures the consumption timestamp is at least the consumed activation timestamp. */
		used_at = now;
		if (activation > used_at)
			used_at = activation;

		/* Takes it for the view first: of windows that ask at once, one gets it. */
		if (root->host.remote != NULL && root->host.remote->activation != NULL) {
			taken = root->host.remote->activation(root->host.remote_context,
							      BIND_REMOTE_ACTIVATION_USE,
							      used_at,
							      &activation,
							      NULL);
			if (!taken)
				return 0;
		}

		/* Advances this agent's consumption timestamp. */
		if (used_at > root->activation_used_ns)
			root->activation_used_ns = used_at;
	}

	/* Succeeded: the window has live transient user activation. */
	return 1;
}

/*
 * Fires a trusted mouse event (it bubbles and can be canceled) at a node.
 */
int
bind_fire_mouse_event(
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	const struct bind_mouse *mouse,
	int *canceled)
{
	return bind_fire_mouse_event_covered(VM_COVER_NONE, window, target, type, mouse, canceled);
}

int
bind_fire_mouse_event_covered(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	const struct bind_mouse *mouse,
	int *canceled)
{
	int status;

	/* A press is the user's activation, unless its pointerdown made it already. */
	if (strcmp(type, "mousedown") == 0 && !mouse->press_activated)
		event_window_press(window, mouse->button);

	/* A MouseEvent at the pointer's place. */
	status = event_fire_covered(cover, window, target, BIND_MOUSE_EVENT, type, BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, mouse, VM_VALUE_NULL, canceled);
	if (status != 0)
		return status;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/*
 * Fires a trusted mouse event at a node with the flags asked for (the
 * boundary events mouseenter and mouseleave neither bubble nor can be
 * canceled) and the other target of a crossing, or NULL.
 */
int
bind_fire_mouse_event_ex(
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	unsigned flags,
	const struct bind_mouse *mouse,
	struct dom_node *related,
	int *canceled)
{
	return bind_fire_mouse_event_ex_covered(VM_COVER_NONE, window, target, type, flags, mouse, related, canceled);
}

int
bind_fire_mouse_event_ex_covered(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	unsigned flags,
	const struct bind_mouse *mouse,
	struct dom_node *related,
	int *canceled)
{
	struct vm_heap *heap;
	vm_value related_value;
	vm_value kept_realm;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &related_value);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The other target's object, when there is one. */
	related_value = VM_VALUE_NULL;
	if (related != NULL) {
		status = bind_wrap(window, related, &related_value);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* A press is the user's activation, unless its pointerdown made it already. */
	if (strcmp(type, "mousedown") == 0 && !mouse->press_activated)
		event_window_press(window, mouse->button);

	/* A MouseEvent at the pointer's place. */
	status = event_fire_covered(cover, window, target, BIND_MOUSE_EVENT, type, flags, mouse, related_value, canceled);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the event is dispatched. */
	return vm_pin_return(heap, mark, 0);
}

/* Reports whether an interface is a MouseEvent or derives from it. */
int
bind_event_is_mouse(
	int interface)
{
	/* The interfaces that carry a pointer's place and button. */
	switch (interface) {
	case BIND_MOUSE_EVENT:
	case BIND_WHEEL_EVENT:
	case BIND_POINTER_EVENT:
		return 1;
	default:
		break;
	}

	/* Any other interface does not. */
	return 0;
}

/*
 * Makes an event of an interface from a constructor's type and init
 * (bubbles, cancelable), for the constructors of the Event interfaces.
 */
int
bind_event_construct(
	struct vm_realm *realm,
	int interface,
	const vm_value *args,
	unsigned count,
	vm_value *result,
	struct bind_event **event)
{
	int status;

	/* The interface's own prototype is the one new.target may replace. */
	status = bind_event_construct_prototype(realm, interface, NULL, args, count, result, event);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/*
 * The same, for an interface derived from interface whose prototype is
 * fallback when new.target gives no object of its own (NULL: the
 * interface's).
 */
int
bind_event_construct_prototype(
	struct vm_realm *realm,
	int interface,
	struct vm_object *fallback,
	const vm_value *args,
	unsigned count,
	vm_value *result,
	struct bind_event **event)
{
	struct bind_window *window;
	struct vm_string *type;
	struct vm_cell *event_root;
	vm_value event_object;
	struct vm_object *subclass;
	struct vm_object *target;
	struct vm_function *fn;
	struct vm_realm *target_realm;
	vm_value init;
	vm_value value;
	int present;
	vm_value fallback_value;
	size_t mark;
	int status;

	/* The type is required. */
	window = bind_window_of(realm);
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to construct the event: 1 argument required, but only 0 present.");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &event_object);
	fallback_value = vm_value_cell(fallback);
	vm_pin_argument(realm->heap, &fallback_value);
	vm_pin_local(realm->heap, &init);
	vm_pin_local(realm->heap, &value);

	/* The type's atom. */
	status = bind_to_atom(realm, args[0], 0, &type);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	type = vm_string_fix(realm->heap, vm_value_cell(type));
	if (type == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The init is a dictionary: an object, or null or undefined for none. */
	init = js_argument(args, count, 1);
	if (!vm_value_is_object(init) && init != VM_VALUE_NULL && init != VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "Failed to construct the event: The provided value is not of type 'EventInit'.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The event. */
	status = bind_event_create(window, interface, type, result, event);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	event_root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/*
	 * A class that extends the interface gets its own prototype (new.target's).  When that is not an object and new.target is
	 * of another realm, the fallback is that realm's Object.prototype: this follows what browsers in wide use do, not the
	 * text of Web IDL, which names the interface's prototype in that realm.
	 */
	event_object = vm_value_cell(vm_object_of(*result));
	if (fallback_value == VM_VALUE_EMPTY)
		fallback_value = vm_value_cell(vm_object_prototype(vm_object_of(event_object)));
	subclass = vm_object_of(fallback_value);

	/* An event the engine makes for itself has no new.target, and keeps the interface's prototype. */
	if (vm_value_is_object(realm->new_target)) {
		target = vm_object_of(realm->new_target);
		if (target->kind == VM_KIND_FUNCTION) {
			fn = (struct vm_function *)target;
			while (vm_value_is_object(fn->bound_target) &&
			    vm_object_of(fn->bound_target)->kind == VM_KIND_FUNCTION)
				fn = (struct vm_function *)vm_object_of(fn->bound_target);
			target_realm = fn->realm;
			if (target_realm != NULL && target_realm != realm && target_realm->object_prototype != NULL)
				fallback_value = vm_value_cell(target_realm->object_prototype);
		}

		/* What new.target says, or the fallback. */
		status = vm_construct_prototype(realm, realm->new_target, vm_object_of(fallback_value), &subclass);
		if (status != 0)
			goto cleanup;
	}
	vm_object_put_prototype(realm->heap, vm_object_now(vm_object_of(event_object)), subclass);

	/* The init's flags. */
	status = bind_get_option(realm, init, "bubbles", &present, &value);
	if (status != 0)
		goto cleanup;
	(*event)->bubbles = vm_to_boolean(value);
	status = bind_get_option(realm, init, "cancelable", &present, &value);
	if (status != 0)
		goto cleanup;
	(*event)->cancelable = vm_to_boolean(value);
	status = bind_get_option(realm, init, "composed", &present, &value);
	if (status != 0)
		goto cleanup;
	(*event)->composed = vm_to_boolean(value);

	/* A UI-derived event also takes UIEventInit's detail (a long) and view (a Window or null). */
	if (event_is_ui(interface)) {
		status = event_take_ui_init(realm, init, *event);
		if (status != 0)
			goto cleanup;
	}

	/* The constructed wrapper now carries the initialized state. */
cleanup:
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the event is made. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Takes an init's relatedTarget (a MouseEvent's or a FocusEvent's): an event target, or nothing (null). */
int
bind_event_init_related(
	struct vm_realm *realm,
	vm_value init,
	struct bind_event *event)
{
	struct bind_listeners *listeners;
	vm_value value;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The member, when the init has one that is not null. */
	status = bind_get_option(realm, init, "relatedTarget", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present || value == VM_VALUE_NULL || value == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);

	/* Only an event target is taken. */
	status = bind_listeners_of(bind_window_of(realm), value, 0, &listeners);
	if (status == EINVAL) {
		status = vm_throw_type_error(realm, "Failed to construct the event: relatedTarget is not of type EventTarget.");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the event has its other target. */
	event->related = value;
	vm_heap_barrier_value(realm->heap, &event->cell, value);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Takes a coordinate of an init (a restricted double: a number that is
 * not NaN or infinite) when the init has it.
 */
static int
event_init_coordinate(
	struct vm_realm *realm,
	vm_value init,
	const char *name,
	int *present,
	double *number)
{
	vm_value value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The member. */
	status = bind_get_option(realm, init, name, present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!*present)
		return vm_pin_return(realm->heap, mark, 0);

	/* A number that is finite. */
	status = vm_to_number(realm, value, number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!isfinite(*number)) {
		status = vm_throw_type_error(realm, "Failed to construct the event: The provided double value is non-finite.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the number is taken. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Takes a long member of an init (a number converted to 32 bits) when the
 * init has it.
 */
static int
event_init_long(
	struct vm_realm *realm,
	vm_value init,
	const char *name,
	int *present,
	int32_t *number)
{
	vm_value value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The member. */
	status = bind_get_option(realm, init, name, present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!*present)
		return vm_pin_return(realm->heap, mark, 0);

	/* Succeeded: the number is converted. */
	status = vm_to_int32(realm, value, number);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Takes a MouseEvent's init into an event made by a constructor, in the
 * order the dictionaries list their members: the modifiers, then button,
 * buttons, clientX, clientY, movementX, movementY, relatedTarget, screenX
 * and screenY.  The page coordinates copy the client ones, as there is
 * no scroll to add.
 */
int
bind_event_init_mouse(
	struct vm_realm *realm,
	vm_value init,
	struct bind_event *event)
{
	vm_value value;
	double number;
	uint32_t whole;
	int32_t signed_number;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &init);
	vm_pin_local(realm->heap, &value);

	/* The modifiers (the parent dictionary's members come first). */
	status = bind_event_init_modifiers(realm, init, event);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The button: a short. */
	status = event_init_long(realm, init, "button", &present, &signed_number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present) {
		whole = (uint32_t)signed_number & 0xffffU;
		if (whole >= 0x8000U)
			event->mouse.button = (int)whole - 0x10000;
		else
			event->mouse.button = (int)whole;
	}

	/* The buttons: an unsigned short. */
	status = bind_get_option(realm, init, "buttons", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present) {
		status = vm_to_uint32(realm, value, &whole);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		event->mouse.buttons = whole & 0xffffU;
	}

	/* The horizontal place. */
	status = event_init_coordinate(realm, init, "clientX", &present, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present) {
		event->mouse.client_x = number;
		event->mouse.page_x = number;
	}

	/* The vertical place. */
	status = event_init_coordinate(realm, init, "clientY", &present, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present) {
		event->mouse.client_y = number;
		event->mouse.page_y = number;
	}

	/* The movement since the last event. */
	status = event_init_long(realm, init, "movementX", &present, &signed_number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present)
		event->movement_x = signed_number;
	status = event_init_long(realm, init, "movementY", &present, &signed_number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present)
		event->movement_y = signed_number;

	/* The other target of a crossing: an event target or nothing. */
	status = bind_event_init_related(realm, init, event);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The place on the screen. */
	status = event_init_coordinate(realm, init, "screenX", &present, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present)
		event->screen_x = number;
	status = event_init_coordinate(realm, init, "screenY", &present, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present)
		event->screen_y = number;

	/* Succeeded: the init is taken. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Copies the pointer of a trusted event into it, in the CSS pixels of the window the event is fired in (the host's
 * places and distances count the window's device pixels); the place on the screen is the place in the viewport, as the
 * window sits at the screen's origin.  A MouseEvent and a WheelEvent tell whole pixels of them, which their getters make.
 * The movement is the step between the whole CSS pixels of the two places, so that the steps of the moves add up to
 * the change of the place.
 */
void
bind_event_set_mouse(
	const struct bind_window *window,
	struct bind_event *event,
	const struct bind_mouse *mouse)
{
	double zoom;

	zoom = window->device_scale > 0.0 ? window->device_scale : 1.0;
	event->mouse = *mouse;
	event->mouse.client_x /= zoom;
	event->mouse.client_y /= zoom;
	event->mouse.page_x /= zoom;
	event->mouse.page_y /= zoom;
	event->mouse.delta_x /= zoom;
	event->mouse.delta_y /= zoom;
	event->screen_x = event->mouse.client_x;
	event->screen_y = event->mouse.client_y;

	/* How far the pointer went since the move before. */
	event->movement_x = (int32_t)(floor(mouse->client_x / zoom) - floor((mouse->client_x - mouse->movement_x) / zoom));
	event->movement_y = (int32_t)(floor(mouse->client_y / zoom) - floor((mouse->client_y - mouse->movement_y) / zoom));
}

/* Tells when the input whose events this thread fires from now on was made, in the monotonic clock's microseconds (0: it did not wait). */
void
bind_event_input_time(
	int64_t input_us)
{
	event_input_us = input_us;
}

/*
 * Reports the window's time at a moment of the monotonic clock in
 * microseconds, not after latest; latest when it cannot be told.
 */
double
bind_event_time_at(
	const struct bind_window *window,
	int64_t made_us,
	double latest)
{
	double stamp;

	/* The window's time at the moment. */
	stamp = event_time_of(window, made_us, latest);

	/* Not before the window began. */
	if (stamp < 0.0)
		stamp = 0.0;

	/* Succeeded: the moment's time. */
	return stamp;
}

/* The time in a window when the input that runs was made; now is the window's time. */
static double
event_input_stamp(
	struct bind_window *window,
	double now)
{
	double stamp;

	/* No input waited, or the window's clock leaps and knows no wait. */
	if (event_input_us == 0 || window->base_ns == 0 || window->clock_origin != 0)
		return now;

	/* The window's time at the input. */
	stamp = event_time_of(window, event_input_us, now);

	/* Nor before the window began or an input before this one. */
	if (stamp < window->input_seen)
		stamp = window->input_seen;
	window->input_seen = stamp;

	/* Succeeded: the input's own time. */
	return stamp;
}

/* The window's time at a moment of the monotonic clock, never after now; now when the moment or the window's clock cannot tell. */
static double
event_time_of(
	const struct bind_window *window,
	int64_t made_us,
	double now)
{
	int64_t ticks;
	double stamp;

	/* No moment, or a clock that leaps and knows no wait. */
	if (made_us == 0 || window->base_ns == 0 || window->clock_origin != 0)
		return now;

	/* The window's time at the moment, in the clock's tenths of a millisecond, and never after now. */
	ticks = made_us / 100 - (int64_t)(window->base_ns / 100000U);
	stamp = window->base_now + (double)ticks / 10.0;
	if (stamp > now)
		stamp = now;

	/* Succeeded: the time. */
	return stamp;
}

/*
 * Makes a trusted event of an interface for the browser to fire at a
 * node, or at the window for NULL, with the flags asked for (bubbles,
 * cancelable, the document as the load's target): the event's object and
 * state, and the target's object, for the caller to fill in and pass to
 * bind_dispatch.
 */
int
bind_event_prepare(
	struct bind_window *window,
	struct dom_node *target,
	int interface,
	const char *type,
	unsigned flags,
	vm_value *event_value,
	vm_value *target_value,
	struct bind_event **event)
{
	struct bind_window *view;
	struct vm_string *name;
	struct vm_cell *event_root;
	struct vm_cell *target_root;
	vm_value override_value;
	size_t mark;
	int status;

	/* The type's atom and the event. */
	name = vm_atom_from_ascii(window->realm->heap, type);
	if (name == NULL)
		return ENOMEM;
	status = bind_event_create(window, interface, name, event_value, event);
	if (status != 0)
		return status;
	event_root = vm_value_as_cell(*event_value);
	status = vm_heap_add_root(window->realm->heap, &event_root);
	if (status != 0)
		return status;
	*target_value = vm_value_cell(window->realm->global);
	target_root = vm_value_as_cell(*target_value);
	status = vm_heap_add_root(window->realm->heap, &target_root);
	if (status != 0) {
		vm_heap_remove_root(window->realm->heap, &event_root);
		return status;
	}

	/*
	 * The browser fires it: trusted, with the flags asked for.  bubbles and
	 * cancelable are what listeners see and what preventDefault honors.
	 */
	(*event)->trusted = 1;
	if ((flags & BIND_EVENT_BUBBLES) != 0)
		(*event)->bubbles = 1;
	if ((flags & BIND_EVENT_CANCELABLE) != 0)
		(*event)->cancelable = 1;
	if ((flags & BIND_EVENT_COMPOSED) != 0)
		(*event)->composed = 1;

	/* The pointer's and the keys' events carry when the input was made, however long the page kept it waiting. */
	if (interface == BIND_KEYBOARD_EVENT || bind_event_is_mouse(interface))
		(*event)->time_stamp = event_input_stamp(window, (*event)->time_stamp);

	/*
	 * The view of the user's pointer, keys and focus is the window of the target's document (none when it has no window).
	 * The surface table's events are made as plain UIEvents, and set a view of their own.
	 */
	if (event_is_ui(interface) && interface != BIND_UI_EVENT) {
		view = target != NULL ? target->document->view : window;
		if (view != NULL)
			vm_write(window->realm->heap, &(*event)->cell, &(*event)->view, vm_value_cell(view->realm->global));
	}

	/* The target: the node's object, or the window. */
	if (target != NULL) {
		status = bind_wrap(window, target, target_value);
		if (status != 0)
			goto cleanup;
		target_root = vm_value_as_cell(*target_value);
	}

	/* The window's load reports the document as its target. */
	if ((flags & BIND_EVENT_DOCUMENT) != 0) {
		mark = vm_pin_enter(window->realm->heap);
		vm_pin_local(window->realm->heap, &override_value);
		status = bind_wrap(window, &window->document->node, &override_value);
		if (status == 0)
			vm_write(window->realm->heap, &(*event)->cell, &(*event)->target_override, override_value);
		vm_pin_leave(window->realm->heap, mark);
		if (status != 0)
			goto cleanup;
	}

	/* Both values are handed to dispatch after wrapping is complete. */
cleanup:
	vm_heap_remove_root(window->realm->heap, &target_root);
	vm_heap_remove_root(window->realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is ready to dispatch. */
	return 0;
}

/* The interface names createEvent accepts, in their folded spelling. */
static const struct {
	const char *name;
	int interface;
} create_event_names[] = {
	{ "event", BIND_EVENT },
	{ "events", BIND_EVENT },
	{ "htmlevents", BIND_EVENT },
	{ "svgevents", BIND_EVENT },
	{ "uievent", BIND_UI_EVENT },
	{ "uievents", BIND_UI_EVENT },
	{ "customevent", BIND_CUSTOM_EVENT },
	{ "mouseevent", BIND_MOUSE_EVENT },
	{ "mouseevents", BIND_MOUSE_EVENT },
	{ "keyboardevent", BIND_KEYBOARD_EVENT },
	{ "focusevent", BIND_FOCUS_EVENT },
	{ "messageevent", BIND_MESSAGE_EVENT },
	{ NULL, 0 }
};

/* The interface names createEvent accepts for interfaces the surface table makes. */
static const struct {
	const char *name;
	const char *interface;
} create_event_surface_names[] = {
	{ "beforeunloadevent", "BeforeUnloadEvent" },
	{ "compositionevent", "CompositionEvent" },
	{ "textevent", "TextEvent" },
	{ NULL, NULL }
};

/*
 * Creates an uninitialized legacy event of the named interface for a branded Document.
 */
int
bind_document_create_event(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct bind_window *window;
	struct bind_event *event;
	struct vm_string *name;
	struct vm_string *type;
	uint32_t surface_number;
	int surface;
	int interface;
	int matched;
	int error;
	size_t index;

	/* A borrowed factory still requires an actual Document receiver. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_DOCUMENT) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* Invalid hosts cannot proceed without a real Document. */
		return EINVAL;
	}

	/* The required interface name is converted exactly once with ASCII folding. */
	if (count < 1U) {
		error = vm_throw_type_error(realm, "createEvent requires an interface name.");
		return error;
	}

	/* Folded atoms let aliases match without running any additional user conversions. */
	error = bind_to_atom(realm, args[0], 1, &name);
	if (error != 0)
		return error;

	/* The accepted legacy names, matched ASCII case-insensitively, select an interface. */
	interface = BIND_NO_PARENT;
	for (index = 0; create_event_names[index].name != NULL; index++) {
		matched = vm_string_equal_ascii(name, create_event_names[index].name);
		if (matched) {
			interface = create_event_names[index].interface;
			break;
		}
	}

	/* The names of the table's interfaces select the table's interface, built on the ancestor the binding has. */
	surface = 0;
	surface_number = 0;
	for (index = 0; interface == BIND_NO_PARENT && create_event_surface_names[index].name != NULL; index++) {
		matched = vm_string_equal_ascii(name, create_event_surface_names[index].name);
		if (!matched)
			continue;
		error = bind_surface_number(create_event_surface_names[index].interface, &surface_number);
		if (error != 0)
			return error;
		error = bind_surface_bind_ancestor(surface_number, &interface);
		if (error != 0)
			return error;
		surface = 1;
	}

	/* Other legacy factories remain outside this scoped foundation. */
	if (interface == BIND_NO_PARENT) {
		error = bind_throw_dom(realm, "NotSupportedError", "This legacy event interface is not supported.");
		return error;
	}

	/* The receiver's relevant Window supplies its event prototype when it has one (a template's contents, that of the document they are for). */
	window = bind_document_window(node->document);
	if (window == NULL)
		window = bind_window_of(realm);

	/* Factories begin with an empty type and an unset initialized flag. */
	type = vm_atom_from_ascii(realm->heap, "");
	if (type == NULL)
		return ENOMEM;

	/* Builds the normal traced state and wrapper before changing its factory readiness. */
	error = bind_event_create(window, interface, type, result, &event);
	if (error != 0)
		return error;

	/* dispatchEvent observes this flag until a legacy initializer succeeds. */
	event->initialized = 0;

	/* An interface of the table takes its own prototype. */
	if (surface) {
		error = bind_surface_event_attach(window, surface_number, *result, event);
		if (error != 0)
			return error;
	}

	/* Succeeded: the caller owns a real, initially uninitialized event. */
	return 0;
}

/* Marks what an event's state refers to. */
static void
event_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct bind_event *event;

	/* The type, the targets and the values carried by an event. */
	event = (struct bind_event *)cell;
	VM_HEAP_VISIT_FIELD(visitor->heap, event->type);
	vm_visit_value(visitor, &event->target);
	vm_visit_value(visitor, &event->current_target);
	vm_visit_value(visitor, &event->detail);
	vm_visit_value(visitor, &event->view);
	vm_visit_value(visitor, &event->submitter);
	vm_visit_value(visitor, &event->source);
	vm_visit_value(visitor, &event->ports);
	vm_visit_value(visitor, &event->target_override);
	vm_visit_value(visitor, &event->related);
	vm_visit_value(visitor, &event->coalesced);
	vm_heap_visit(visitor->heap, &event->target_range);
	vm_heap_visit(visitor->heap, &event->target_root);
	vm_visit_values(visitor, event->surface_value, BIND_EVENT_SURFACE_SLOTS);
	VM_HEAP_VISIT_FIELD(visitor->heap, event->path);
	VM_HEAP_VISIT_FIELD(visitor->heap, event->path_closed);
	VM_HEAP_VISIT_FIELD(visitor->heap, event->origin);
	VM_HEAP_VISIT_FIELD(visitor->heap, event->last_event_id);

	/* ErrorEvent strings remain reachable through every retained event wrapper. */
	VM_HEAP_VISIT_FIELD(visitor->heap, event->error_message);

	/* Filename is independently converted to Unicode scalar text. */
	VM_HEAP_VISIT_FIELD(visitor->heap, event->error_filename);

	/* A key event's key and code. */
	VM_HEAP_VISIT_FIELD(visitor->heap, event->key);
	VM_HEAP_VISIT_FIELD(visitor->heap, event->code);

	/* A pointer event's kind, when a constructor named one. */
	if (event->pointer_kind != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, event->pointer_kind);
}

/* Marks the types and callbacks of a target's listeners. */
static void
listeners_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct bind_listeners *listeners;
	size_t index;

	/* The realm the target was made in. */
	listeners = (struct bind_listeners *)cell;
	if (listeners->home != NULL && listeners->home->managed)
		vm_visit_fixed(visitor, &listeners->home->cell);

	/* The state of the signal these are the listeners of. */
	if (listeners->abort != NULL)
		vm_visit_fixed(visitor, &listeners->abort->cell);

	/* The cell of the object these are the listeners of. */
	if (listeners->payload != NULL)
		vm_visit_fixed(visitor, listeners->payload);

	/* Each listener's type and callback (a callback is kept nowhere else by its address, so it may move). */
	for (index = 0; index < listeners->count; index++) {
		VM_HEAP_VISIT_FIELD(visitor->heap, listeners->items[index].type);
		vm_visit_value(visitor, &listeners->items[index].callback);
		VM_HEAP_VISIT_FIELD(visitor->heap, listeners->items[index].source);
		if (listeners->items[index].incumbent != NULL && listeners->items[index].incumbent->managed)
			vm_visit_fixed(visitor, &listeners->items[index].incumbent->cell);
		if (listeners->items[index].signal != NULL)
			vm_visit_fixed(visitor, &listeners->items[index].signal->cell);
	}
}

#if VM_HEAP_NEW
/* Unwatches every listener signal and frees the array of a dead target's listeners. */
static void
listeners_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct bind_listeners *listeners;
	size_t index;

	UNUSED_PARAMETER(heap);

	/* Removes this target from each watching signal before freeing the listener array. */
	listeners = (struct bind_listeners *)native;
	for (index = 0; index < listeners->count; index++) {
		if (listeners->items[index].signal != NULL)
			bind_abort_unwatch(listeners->items[index].signal, listeners);
	}

	/* Releases the array and leaves the finalized body empty. */
	free(listeners->items);
	listeners->items = NULL;
	listeners->count = 0U;
	listeners->capacity = 0U;
}
#else
/* Frees the array of a dead target's listeners. */
static void
listeners_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct bind_listeners *listeners;

	UNUSED_PARAMETER(heap);

	/* The array is the only thing outside the heap. */
	listeners = (struct bind_listeners *)cell;
	free(listeners->items);
}
#endif

/* Finds the event state a method's this value stands for, throwing a TypeError otherwise. */
static int
event_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct bind_event **event)
{
	int status;

	/* The state, or the error of a method on the wrong object. */
	*event = bind_event_of(this_value);
	if (*event == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the event is found. */
	return 0;
}

/*
 * Finds the event state a getter's this value stands for when the event is
 * of an interface or derives from it, throwing a TypeError otherwise.
 */
int
bind_event_this(
	struct vm_realm *realm,
	vm_value this_value,
	int interface,
	struct bind_event **event)
{
	int walk;
	int status;

	/* The state, or the error of a getter on the wrong object. */
	*event = bind_event_of(this_value);
	if (*event == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The event's interface must be the one the getter belongs to, or derive from it. */
	for (walk = (*event)->interface; walk != BIND_NO_PARENT; walk = bind_interface_parent(walk)) {
		if (walk == interface)
			return 0;
	}

	/* An event of an unrelated interface is the wrong kind of object. */
	status = bind_throw_illegal(realm);
	return status;
}

/*
 * Makes an object that has no state of its own (one no script has seen, and
 * the caller keeps alive) an event target, with an empty set of listeners.
 */
int
bind_event_target_init(
	struct vm_realm *realm,
	struct vm_object *object)
{
	struct vm_cell *listeners;
#if VM_HEAP_NEW
	struct vm_native *native;
#endif

	/* The object in use: the caller may have one that was replaced. */
	object = vm_object_now(object);

	/* The empty set of listeners. */
#if VM_HEAP_NEW
	native = vm_native_new(realm->heap, &listeners_class, sizeof(struct bind_listeners));
	if (native == NULL)
		return ENOMEM;
	listeners = &native->cell;
#else
	listeners = vm_heap_alloc(realm->heap, &listeners_type, sizeof(struct bind_listeners));
	if (listeners == NULL)
		return ENOMEM;
#endif

	/* They keep the realm they are of. */
	((struct bind_listeners *)listeners)->home = realm;
	vm_heap_barrier(realm->heap, listeners, realm);

	/* The wrapper owns the listener cell through its internal slot. */
	object->kind = VM_KIND_PLATFORM;
#if VM_HEAP_NEW
	vm_write(realm->heap, object, &object->internal, vm_value_cell(listeners));
#else
	object->internal = vm_value_cell(listeners);
	vm_heap_barrier(realm->heap, &object->cell, listeners);
#endif

	/* Succeeded: the object is an event target. */
	return 0;
}

/*
 * Finds the cell of its own that an event target made with one keeps (an
 * OffscreenCanvas's), when it is of the type asked for; NULL for any other
 * value.
 */
struct vm_cell *
bind_event_target_payload(
	vm_value value,
	const struct vm_cell_type *type)
{
	struct vm_object *object;
	struct bind_listeners *listeners;
	struct vm_cell *cell;
	int is_object;
	int is_cell;

	/* A platform object whose internal slot is the cell of its listeners. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return NULL;
	object = vm_object_of(value);
	is_cell = vm_value_is_cell(object->internal);
	if (object->kind != VM_KIND_PLATFORM || !is_cell)
		return NULL;
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &listeners_class.cell)
		return NULL;
#else
	if (cell->type != &listeners_type)
		return NULL;
#endif

	/* The cell they keep, when it is of the type. */
	listeners = (struct bind_listeners *)cell;
	if (listeners->payload == NULL || listeners->payload->type != type)
		return NULL;

	/* Succeeded: the object's own cell. */
	return listeners->payload;
}

/* Makes an event target of its own, with an empty set of listeners (new EventTarget()). */
static int
event_target_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *object;
	struct vm_object *prototype;
	struct vm_cell *root;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The object, of the prototype the construction asks for. */
	window = bind_window_of(realm);
	status = vm_construct_prototype(realm, realm->new_target, window->prototypes[BIND_EVENT_TARGET], &prototype);
	if (status != 0)
		return status;
	object = vm_object_create(realm->heap, prototype);
	if (object == NULL)
		return ENOMEM;

	/* Its listeners, whose allocation may collect. */
	root = &object->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	status = bind_event_target_init(realm, object);
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Succeeded: the target is made. */
	*result = vm_value_cell(object);
	return 0;
}

/* Adds a listener for a type, unless the same one is there (addEventListener). */
static int
event_add_listener(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_listeners *listeners;
	struct bind_listener listener;
	struct bind_abort *signal;
	struct vm_string *type;
	vm_value target;
	vm_value callback;
	size_t index;
	int capture;
	int once;
	int passive;
	int found;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &callback);
	vm_pin_local(realm->heap, &target);

	/* The target (a function called plainly is the window's). */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	target = this_value;
	if (target == VM_VALUE_UNDEFINED || target == VM_VALUE_NULL)
		target = vm_value_cell(realm->global);

	/* The type, the callback and the options. */
	status = bind_to_atom(realm, js_argument(args, count, 0), 0, &type);
	if (status != 0)
		return status;
	type = vm_string_fix(realm->heap, vm_value_cell(type));
	if (type == NULL)
		return ENOMEM;
	callback = js_argument(args, count, 1);
	status = event_listener_options(realm, js_argument(args, count, 2), &capture, &once, &passive);
	if (status != 0)
		return status;
	status = event_listener_signal(realm, js_argument(args, count, 2), &signal);
	if (status != 0)
		return status;

	/* A null callback adds nothing. */
	if (callback == VM_VALUE_NULL || callback == VM_VALUE_UNDEFINED)
		return 0;

	/* The target's listeners. */
	status = bind_listeners_of(window, target, 1, &listeners);
	if (status == EINVAL) {
		status = bind_throw_illegal(realm);
		return status;
	} else if (status != 0) {
		return status;
	}

	/* A signal aborted already adds nothing. */
	if (signal != NULL && signal->aborted)
		return 0;

	/* The same listener is added once. */
	found = bind_listeners_find(listeners, type, callback, capture, 0, &index);
	if (found)
		return 0;

	/* The listener at the end. */
	listener.type = type;
	listener.callback = callback;
	listener.capture = capture;
	listener.once = once;
	listener.handler = 0;
	listener.source = NULL;
	listener.inactive = 0;
	listener.passive = passive;
	if (passive < 0)
		listener.passive = bind_default_passive(window, target, type);
	listener.generation = window->document->generation;
	listener.incumbent = vm_incumbent_realm(realm->heap);
	listener.signal = signal;
	status = bind_listeners_add(realm->heap, listeners, &listener, listeners->count);
	if (status != 0)
		return status;
	bind_scroll_watch(window, target, type);

	/* Succeeded: the listener is added. */
	return 0;
}

/* Removes a listener for a type (removeEventListener). */
static int
event_remove_listener(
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
	int capture;
	int found;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &target);

	/* The target (a function called plainly is the window's). */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	target = this_value;
	if (target == VM_VALUE_UNDEFINED || target == VM_VALUE_NULL)
		target = vm_value_cell(realm->global);

	/* The type and the capture flag, the only option a removal reads. */
	status = bind_to_atom(realm, js_argument(args, count, 0), 0, &type);
	if (status != 0)
		return status;
	type = vm_string_fix(realm->heap, vm_value_cell(type));
	if (type == NULL)
		return ENOMEM;
	status = event_listener_capture(realm, js_argument(args, count, 2), &capture);
	if (status != 0)
		return status;

	/* The target's listeners. */
	status = bind_listeners_of(window, target, 0, &listeners);
	if (status == EINVAL) {
		status = bind_throw_illegal(realm);
		return status;
	} else if (status != 0) {
		return status;
	}

	/* The listener, if the target has it. */
	if (listeners == NULL)
		return 0;
	found = bind_listeners_find(listeners, type, js_argument(args, count, 1), capture, 0, &index);
	if (found)
		bind_listeners_remove(listeners, index);

	/* Succeeded: the listener is gone. */
	return 0;
}

/* Dispatches an event a script made, and reports whether no listener canceled it (dispatchEvent). */
static int
event_dispatch_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	struct bind_window *window;
	struct bind_listeners *listeners;
	struct bind_event *event;
	vm_value target;
	int canceled;
	int status;

	/* The target (a function called plainly is the window's). */
	cover = vm_cover_native(realm, event_dispatch_method);
	window = bind_window_of(realm);
	target = this_value;
	if (target == VM_VALUE_UNDEFINED || target == VM_VALUE_NULL)
		target = vm_value_cell(realm->global);
	vm_pin_argument(realm->heap, &target);
	status = bind_listeners_of(window, target, 0, &listeners);
	if (status == EINVAL) {
		status = bind_throw_illegal(realm);
		return status;
	} else if (status != 0) {
		return status;
	}

	/* The event, which must not be in a dispatch already. */
	event = bind_event_of(js_argument(args, count, 0));
	if (event == NULL) {
		status = vm_throw_type_error(realm, "Failed to execute 'dispatchEvent': parameter 1 is not of type 'Event'.");
		return status;
	} else if (event->dispatching || !event->initialized) {
		status = bind_throw_dom(realm, "InvalidStateError", "The event is uninitialized or already being dispatched.");
		return status;
	}

	/* A script's event is not trusted. */
	event->trusted = 0;
	status = bind_click_dispatch_covered(cover, window, target, js_argument(args, count, 0), &canceled);
	if (status != 0)
		return status;

	/* True unless a listener canceled it. */
	*result = VM_VALUE_TRUE;
	if (canceled)
		*result = VM_VALUE_FALSE;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/* Reads addEventListener's third argument: a Boolean capture, or a dictionary with capture, once and passive (passive is -1 when it gave none). */
static int
event_listener_options(
	struct vm_realm *realm,
	vm_value options,
	int *capture,
	int *once,
	int *passive)
{
	vm_value value;
	int present;
	int is_object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &options);
	vm_pin_local(realm->heap, &value);

	/* The capture flag, which a value that is not an object is. */
	*once = 0;
	*passive = -1;
	status = event_listener_capture(realm, options, capture);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	is_object = vm_value_is_object(options);
	if (!is_object)
		return vm_pin_return(realm->heap, mark, 0);

	/* The dictionary's other members. */
	status = bind_get_option(realm, options, "once", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*once = vm_to_boolean(value);
	status = bind_get_option(realm, options, "passive", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present)
		*passive = vm_to_boolean(value);

	/* Succeeded: the options are read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads the capture flag of addEventListener's or removeEventListener's third argument. */
static int
event_listener_capture(
	struct vm_realm *realm,
	vm_value options,
	int *capture)
{
	vm_value value;
	int present;
	int is_object;
	size_t mark;
	int status;

	/* A value that is not an object is the capture flag. */
	*capture = 0;
	is_object = vm_value_is_object(options);
	if (!is_object) {
		*capture = vm_to_boolean(options);
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The dictionary's member. */
	status = bind_get_option(realm, options, "capture", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*capture = vm_to_boolean(value);

	/* Succeeded: the flag is read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads addEventListener's option signal: NULL when it gave none, a TypeError when it is not an AbortSignal. */
static int
event_listener_signal(
	struct vm_realm *realm,
	vm_value options,
	struct bind_abort **signal)
{
	vm_value value;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The member, which only a dictionary has. */
	*signal = NULL;
	status = bind_get_option(realm, options, "signal", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present)
		return vm_pin_return(realm->heap, mark, 0);

	/* Null and every other value that is no signal are refused. */
	*signal = bind_abort_of(realm, value);
	if (*signal == NULL) {
		status = vm_throw_type_error(realm, "Failed to execute 'addEventListener' on 'EventTarget': Failed to read the 'signal' property from 'AddEventListenerOptions': Failed to convert value to 'AbortSignal'.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the signal is read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether a set of listeners has one of a signal. */
static int
event_signal_held(
	const struct bind_listeners *listeners,
	const struct bind_abort *signal)
{
	size_t index;

	/* Looks at each listener's signal. */
	for (index = 0; index < listeners->count; index++) {
		if (listeners->items[index].signal == signal)
			return 1;
	}

	/* None of them is of this signal. */
	return 0;
}

/* Makes an Event (new Event(type, init)). */
static int
event_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event with its type and init. */
	status = bind_event_construct(realm, BIND_EVENT, args, count, result, &event);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* Makes a UIEvent (new UIEvent(type, init)); the shared constructor takes its view and detail. */
static int
event_construct_ui(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event with its type and init. */
	status = bind_event_construct(realm, BIND_UI_EVENT, args, count, result, &event);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* Makes a MouseEvent (new MouseEvent(type, init)) with the init's place, button and modifiers. */
static int
event_construct_mouse(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_cell *event_root;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event with its type and init. */
	status = bind_event_construct(realm, BIND_MOUSE_EVENT, args, count, result, &event);
	if (status != 0)
		return status;

	/* The pointer's part of the init. */
	event_root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return status;
	status = bind_event_init_mouse(realm, js_argument(args, count, 1), event);
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* Makes a CustomEvent (new CustomEvent(type, init)) with the init's detail. */
static int
event_construct_custom(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_cell *event_root;
	vm_value value;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event with its type and init. */
	status = bind_event_construct(realm, BIND_CUSTOM_EVENT, args, count, result, &event);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &value);

	/* The detail. */
	event_root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return status;
	status = bind_get_option(realm, js_argument(args, count, 1), "detail", &present, &value);
	if (status == 0 && present) {
		event->detail = value;
		vm_heap_barrier_value(realm->heap, &event->cell, value);
	}
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* Makes a MessageEvent (new MessageEvent(type, init)) with its message fields. */
static int
event_construct_message(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_string *text;
	struct vm_cell *event_root;
	vm_value value;
	vm_value ports;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event with its type and common init. */
	status = bind_event_construct(realm, BIND_MESSAGE_EVENT, args, count, result, &event);
	if (status != 0)
		return status;
	event_root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &value);
	vm_pin_local(realm->heap, &ports);

	/* Its cloned value (the constructor keeps the value itself). */
	status = bind_get_option(realm, js_argument(args, count, 1), "data", &present, &value);
	if (status != 0)
		goto cleanup;
	if (present) {
		event->detail = value;
		vm_heap_barrier_value(realm->heap, &event->cell, value);
	}

	/* The origin and the last event id are strings. */
	status = bind_get_option(realm, js_argument(args, count, 1), "origin", &present, &value);
	if (status != 0)
		goto cleanup;
	if (present) {
		status = bind_to_string(realm, value, &text);
		if (status != 0)
			goto cleanup;
		event->origin = text;
		vm_heap_barrier(realm->heap, &event->cell, text);
	}

	/* The second string follows the same conversion. */
	status = bind_get_option(realm, js_argument(args, count, 1), "lastEventId", &present, &value);
	if (status != 0)
		goto cleanup;
	if (present) {
		status = bind_to_string(realm, value, &text);
		if (status != 0)
			goto cleanup;
		event->last_event_id = text;
		vm_heap_barrier(realm->heap, &event->cell, text);
	}

	/* The sending context. */
	status = bind_get_option(realm, js_argument(args, count, 1), "source", &present, &value);
	if (status != 0)
		goto cleanup;
	if (present) {
		event->source = value;
		vm_heap_barrier_value(realm->heap, &event->cell, value);
	}

	/* The ports of the init, copied; without them the event makes an empty list when it is asked. */
	status = bind_get_option(realm, js_argument(args, count, 1), "ports", &present, &value);
	if (status != 0)
		goto cleanup;
	if (present) {
		status = event_ports_of_init(realm, value, &ports);
		if (status != 0)
			goto cleanup;

		/* The event keeps its own list. */
		vm_write(realm->heap, &event->cell, &event->ports, ports);
	}

	/* The message fields are now stored on its traced event state. */
cleanup:
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/*
 * Makes the ports of a script's init (sequence<MessagePort>): a new array of
 * what the given iterable gives, each of which must be a MessagePort.  ports is
 * a slot the caller has pinned.
 */
static int
event_ports_of_init(
	struct vm_realm *realm,
	vm_value given,
	vm_value *ports)
{
	vm_value iterator;
	vm_value item;
	vm_value kind;
	uint32_t length;
	size_t mark;
	int is_object;
	int done;
	int status;

	/* Only an object can be a sequence. */
	is_object = vm_value_is_object(given);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Failed to construct 'MessageEvent': The provided value cannot be converted to a sequence.");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &given);
	vm_pin_local(realm->heap, &iterator);
	vm_pin_local(realm->heap, &item);
	vm_pin_local(realm->heap, &kind);

	/* The event's own list, empty so far. */
	status = js_builtin_array(realm, NULL, 0, ports);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The iteration, whose lack is a TypeError of the engine's. */
	status = vm_iter_start(realm, given, &iterator);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Takes each value the iterable gives, in its order. */
	length = 0;
	for (;;) {
		/* The next value, or the end of the list. */
		status = vm_iter_next(realm, iterator, &item, &done);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* The iterable has no more. */
		if (done)
			break;

		/* What the value is: 0 says it is no port. */
		status = bind_port_kind(realm, VM_VALUE_UNDEFINED, &item, 1U, &kind);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Anything else than a port refuses the whole list. */
		if (kind == vm_value_int32(0)) {
			status = vm_throw_type_error(realm, "Failed to construct 'MessageEvent': Failed to convert value to 'MessagePort'.");
			return vm_pin_return(realm->heap, mark, status);
		}

		/* The port takes the next place of the event's list. */
		status = vm_object_define(realm->heap, vm_object_of(*ports), vm_value_int32((int32_t)length), item, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* The place after it is the next one's. */
		length++;
	}

	/* Succeeded: the list is whole. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes a PageTransitionEvent (new PageTransitionEvent(type, init)) with its persisted flag. */
static int
event_construct_page_transition(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_cell *event_root;
	vm_value value;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event with its type and common init. */
	status = bind_event_construct(realm, BIND_PAGE_TRANSITION_EVENT, args, count, result, &event);
	if (status != 0)
		return status;
	event_root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &value);

	/* Its persisted flag, false unless the init says so. */
	status = bind_get_option(realm, js_argument(args, count, 1), "persisted", &present, &value);
	if (status != 0)
		goto cleanup;
	event->persisted = vm_to_boolean(value);

	/* The flag is now stored on the event's state. */
cleanup:
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* Reads the native persisted flag of a PageTransitionEvent. */
static int
event_page_transition_persisted(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a genuine PageTransitionEvent has the flag. */
	event = bind_event_of(this_value);
	if (event == NULL || event->interface != BIND_PAGE_TRANSITION_EVENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the flag is read. */
	*result = event->persisted ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	return 0;
}

/* Constructs a genuine ErrorEvent after converting its complete inherited dictionary. */
static int
event_construct_error(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_string *type;
	struct vm_cell *event_root;
	vm_value wrapper;
	struct vm_object *prototype;
	vm_value init;
	vm_value member;
	int object;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A required type is converted before the optional dictionary is examined. */
	if (count < 1U) {
		status = vm_throw_type_error(realm, "ErrorEvent requires an event type.");
		return status;
	}

	/* Intern the converted type before allocating its traced native state. */
	status = bind_to_atom(realm, args[0], 0, &type);
	if (status != 0)
		return status;
	type = vm_string_fix(realm->heap, vm_value_cell(type));
	if (type == NULL)
		return ENOMEM;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &init);
	vm_pin_local(realm->heap, &member);
	vm_pin_local(realm->heap, &wrapper);

	/* WebIDL dictionaries accept null and undefined, but reject other primitives. */
	init = js_argument(args, count, 1);
	object = vm_value_is_object(init);
	if (!object &&
	    init != VM_VALUE_NULL &&
	    init != VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "ErrorEventInit must be a dictionary.");
		return status;
	}

	/* Retain the wrapper and its entire partially converted state through reentrant getters. */
	status = bind_event_create(bind_window_of(realm), BIND_ERROR_EVENT, type, result, &event);
	if (status != 0)
		return status;
	event_root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Convert inherited EventInit members in lexical order before derived members. */
	status = bind_get_option(realm, init, "bubbles", &present, &member);
	if (status != 0)
		goto cleanup;
	event->bubbles = vm_to_boolean(member);
	status = bind_get_option(realm, init, "cancelable", &present, &member);
	if (status != 0)
		goto cleanup;
	event->cancelable = vm_to_boolean(member);
	status = bind_get_option(realm, init, "composed", &present, &member);
	if (status != 0)
		goto cleanup;
	event->composed = vm_to_boolean(member);

	/* Derived members follow colno, error, filename, lineno, message. */
	status = bind_get_option(realm, init, "colno", &present, &member);
	if (status != 0)
		goto cleanup;

	/* Convert an explicitly supplied column number. */
	if (present) {
		status = vm_to_uint32(realm, member, &event->error_column);
		if (status != 0)
			goto cleanup;
	}

	/* Store the exact arbitrary error value before any later getter can collect. */
	status = bind_get_option(realm, init, "error", &present, &member);
	if (status != 0)
		goto cleanup;
	event->detail = member;
	vm_heap_barrier_value(realm->heap, &event->cell, member);

	/* Filename is a USVString rather than an unmodified DOMString. */
	status = bind_get_option(realm, init, "filename", &present, &member);
	if (status != 0)
		goto cleanup;

	/* Convert an explicitly supplied source filename. */
	if (present) {
		status = bind_event_scalar_string(realm, member, &event->error_filename);
		if (status != 0)
			goto cleanup;
		vm_heap_barrier(realm->heap, &event->cell, event->error_filename);
	}

	/* Line numbers use ordinary WebIDL unsigned-long modulo conversion. */
	status = bind_get_option(realm, init, "lineno", &present, &member);
	if (status != 0)
		goto cleanup;

	/* Convert an explicitly supplied line number. */
	if (present) {
		status = vm_to_uint32(realm, member, &event->error_line);
		if (status != 0)
			goto cleanup;
	}

	/* Message preserves DOMString code units, including unmatched surrogates. */
	status = bind_get_option(realm, init, "message", &present, &member);
	if (status != 0)
		goto cleanup;

	/* Convert an explicitly supplied message. */
	if (present) {
		status = bind_to_string(realm, member, &event->error_message);
		if (status != 0)
			goto cleanup;
		vm_heap_barrier(realm->heap, &event->cell, event->error_message);
	}

	/* Only after argument conversion does subclass construction consult new.target.prototype. */
	wrapper = vm_value_cell(vm_object_of(*result));
	status = vm_construct_prototype(realm, realm->new_target, vm_object_prototype(vm_object_now(vm_object_of(wrapper))), &prototype);
	if (status != 0)
		goto cleanup;
	vm_object_put_prototype(realm->heap, vm_object_now(vm_object_of(wrapper)), prototype);

cleanup:
	/* The returned wrapper owns its state; failure releases the same temporary root. */
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the native immutable payload is ready for normal EventTarget dispatch. */
	return 0;
}

/* Repairs unmatched surrogate code units for ErrorEventInit.filename. */
int
bind_event_scalar_string(
	struct vm_realm *realm,
	vm_value given,
	struct vm_string **text)
{
	struct vm_string *converted;
	struct wb_buffer bytes;
	int status;

	/* Complete script conversion before extracting stable scalar bytes. */
	status = bind_to_string(realm, given, &converted);
	if (status != 0)
		return status;
	wb_buffer_init(&bytes);
	status = vm_string_to_utf8(converted, &bytes);
	if (status != 0) {
		wb_buffer_release(&bytes);
		return status;
	}

	/* The native state takes ownership before any later script getter runs. */
	*text = vm_string_from_utf8(realm->heap, wb_buffer_string(&bytes), bytes.length);
	wb_buffer_release(&bytes);
	if (*text == NULL)
		return ENOMEM;

	/* Succeeded: valid surrogate pairs survive and lone surrogates become U+FFFD. */
	return 0;
}

/* Requires the actual native ErrorEvent interface rather than a mutable prototype chain. */
static int
event_error_this(
	struct vm_realm *realm,
	vm_value receiver,
	struct bind_event **event)
{
	int status;

	/* Event identity is recovered only from the platform wrapper's native cell. */
	*event = bind_event_of(receiver);
	if (*event == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Other genuine Event subclasses cannot borrow ErrorEvent getters. */
	if ((*event)->interface != BIND_ERROR_EVENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the payload belongs to this interface. */
	return 0;
}

/* Reads the native ErrorEvent message without consulting script-owned properties. */
static int
event_error_message(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_string *text;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Reject forged receivers before reading any native payload. */
	status = event_error_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* An omitted string member has the empty-string default. */
	text = event->error_message;
	if (text == NULL) {
		text = vm_atom_from_ascii(realm->heap, "");
		if (text == NULL)
			return ENOMEM;
	}

	/* Succeeded: the event retains the published string. */
	*result = vm_value_cell(text);
	return 0;
}

/* Reads the native ErrorEvent filename without consulting script-owned properties. */
static int
event_error_filename(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_string *text;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Reject forged receivers before reading any native payload. */
	status = event_error_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* An omitted string member has the empty-string default. */
	text = event->error_filename;
	if (text == NULL) {
		text = vm_atom_from_ascii(realm->heap, "");
		if (text == NULL)
			return ENOMEM;
	}

	/* Succeeded: the event retains the published string. */
	*result = vm_value_cell(text);
	return 0;
}

/* Reads the native ErrorEvent line without consulting script-owned properties. */
static int
event_error_line(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Reject forged receivers before reading any native payload. */
	status = event_error_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the full unsigned range is represented exactly as a Number. */
	*result = vm_value_number((double)event->error_line);
	return 0;
}

/* Reads the native ErrorEvent column without consulting script-owned properties. */
static int
event_error_column(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Reject forged receivers before reading any native payload. */
	status = event_error_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the full unsigned range is represented exactly as a Number. */
	*result = vm_value_number((double)event->error_column);
	return 0;
}

/* Reads the native ErrorEvent value without consulting script-owned properties. */
static int
event_error_value(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Reject forged receivers before reading any native payload. */
	status = event_error_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: arbitrary values preserve their original identity. */
	*result = event->detail;
	return 0;
}

/* Reports the event's type (type). */
static int
event_type(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the type is reported. */
	*result = vm_value_cell(event->type);
	return 0;
}

/* Reports the event's target (target, srcElement). */
static int
event_target(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the target is reported. */
	*result = event->target;
	return 0;
}

/* Reports the target whose listeners run now (currentTarget). */
static int
event_current_target(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the current target is reported. */
	*result = event->current_target;
	return 0;
}

/* Reports the dispatch's phase (eventPhase). */
static int
event_phase(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the phase is reported. */
	*result = vm_value_int32(event->phase);
	return 0;
}

/* Reports whether the event bubbles (bubbles). */
static int
event_bubbles(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	*result = vm_value_boolean(event->bubbles);
	return 0;
}

/* Reports whether the event can be canceled (cancelable). */
static int
event_cancelable(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	*result = vm_value_boolean(event->cancelable);
	return 0;
}

/* Reports whether a listener canceled the event (defaultPrevented). */
static int
event_default_prevented(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	*result = vm_value_boolean(event->canceled);
	return 0;
}

/* Reports false once the event is canceled (the old returnValue). */
static int
event_return_value_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the opposite of the canceled flag. */
	*result = vm_value_boolean(!event->canceled);
	return 0;
}

/* Cancels the event, as preventDefault does, when returnValue is set false; true changes nothing. */
static int
event_return_value_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int value;
	int status;

	/* The event. */
	*result = VM_VALUE_UNDEFINED;
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Only false cancels, and only what can be canceled outside a passive listener. */
	value = vm_to_boolean(js_argument(args, count, 0));
	if (!value && event->cancelable && !event->passive_call)
		event->canceled = 1;

	/* Succeeded: the event is as the script asked. */
	return 0;
}

/* Reports whether the event's propagation is stopped (the old cancelBubble). */
static int
event_cancel_bubble_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the stop flag is reported. */
	*result = vm_value_boolean(event->stop);
	return 0;
}

/* Stops propagation when cancelBubble is set true; false changes nothing. */
static int
event_cancel_bubble_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int value;
	int status;

	/* The event. */
	*result = VM_VALUE_UNDEFINED;
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Only true stops. */
	value = vm_to_boolean(js_argument(args, count, 0));
	if (value)
		event->stop = 1;

	/* Succeeded: the event is as the script asked. */
	return 0;
}

/* Reports whether the browser fired the event rather than a script (isTrusted). */
static int
event_is_trusted(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	*result = vm_value_boolean(event->trusted);
	return 0;
}

/* Reports when the event was made, in the window's milliseconds (timeStamp). */
static int
event_time_stamp(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the time is reported. */
	*result = vm_value_number(event->time_stamp);
	return 0;
}

/* Cancels the event, when it can be canceled (preventDefault). */
static int
event_prevent_default(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	*result = VM_VALUE_UNDEFINED;
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* An event that can be canceled is, unless a passive listener runs. */
	if (event->cancelable && !event->passive_call)
		event->canceled = 1;

	/* Succeeded: the default action will not happen. */
	return 0;
}

/* Stops the dispatch after the current target's listeners (stopPropagation). */
static int
event_stop_propagation(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	*result = VM_VALUE_UNDEFINED;
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: no further target gets the event. */
	event->stop = 1;
	return 0;
}

/* Stops the dispatch after the current listener (stopImmediatePropagation). */
static int
event_stop_immediate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	*result = VM_VALUE_UNDEFINED;
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: no further listener gets the event. */
	event->stop = 1;
	event->stop_immediate = 1;
	return 0;
}

/*
 * Reports a place the way the event's interface does: a MouseEvent tells
 * whole pixels (rounded down), a PointerEvent keeps the fraction.
 */
static double
event_place(
	const struct bind_event *event,
	double place)
{
	/* A PointerEvent's place is exact. */
	if (event->interface == BIND_POINTER_EVENT)
		return place;

	/* Succeeded: the place in whole pixels. */
	return floor(place);
}

/*
 * Reports a place in the target the way the event's interface does: a
 * MouseEvent tells whole pixels (rounded to the nearest, halves away from
 * zero), a PointerEvent keeps the fraction.
 */
static double
event_offset_place(
	const struct bind_event *event,
	double place)
{
	/* A PointerEvent's place is exact. */
	if (event->interface == BIND_POINTER_EVENT)
		return place;

	/* Succeeded: the place in whole pixels. */
	return round(place);
}

/* Reports the pointer's horizontal place in the viewport (clientX, x). */
static int
event_client_x(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the place is reported. */
	*result = vm_value_number(event_place(event, event->mouse.client_x));
	return 0;
}

/* Reports the pointer's vertical place in the viewport (clientY, y). */
static int
event_client_y(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the place is reported. */
	*result = vm_value_number(event_place(event, event->mouse.client_y));
	return 0;
}

/* Reports the pointer's horizontal place in the document (pageX). */
static int
event_page_x(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the place is reported. */
	*result = vm_value_number(event_place(event, event->mouse.page_x));
	return 0;
}

/* Reports the pointer's vertical place in the document (pageY). */
static int
event_page_y(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the place is reported. */
	*result = vm_value_number(event_place(event, event->mouse.page_y));
	return 0;
}

/*
 * Reports the pointer's place in the padding edge of the event's target,
 * horizontally or vertically (offsetX, offsetY): the place in the
 * viewport less where the target's padding box starts.  The page's place
 * stands for a target that is no element or has no box.
 */
static int
event_offset(
	struct vm_realm *realm,
	vm_value this_value,
	int vertical,
	vm_value *result)
{
	struct bind_event *event;
	struct bind_window *window;
	struct dom_node *node;
	double origin_x;
	double origin_y;
	double place_x;
	double place_y;
	int status;

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* The place in the document, unless the target says more. */
	if (vertical)
		*result = vm_value_number(event_offset_place(event, event->mouse.page_y));
	else
		*result = vm_value_number(event_offset_place(event, event->mouse.page_x));

	/* The target, or its parent element for a text. */
	node = bind_node_of(event->target);
	if (node != NULL && node->type != DOM_ELEMENT)
		node = node->parent;
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	/* Where the target's padding box starts; without a box, the place in the document. */
	window = bind_window_of(realm);
	if (!bind_element_padding_origin(window, (struct dom_element *)node, &origin_x, &origin_y))
		return 0;

	/* The pointer where the layout placed what it is on: the transforms of the target and around it undone. */
	place_x = event->mouse.client_x;
	place_y = event->mouse.client_y;
	bind_element_layout_point(window, (struct dom_element *)node, &place_x, &place_y);

	/* Succeeded: the place in the target. */
	if (vertical)
		*result = vm_value_number(event_offset_place(event, place_y - origin_y));
	else
		*result = vm_value_number(event_offset_place(event, place_x - origin_x));
	return 0;
}

/* Reports the pointer's horizontal place in the target (offsetX). */
static int
event_offset_x(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The place. */
	status = event_offset(realm, this_value, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the place is reported. */
	return 0;
}

/* Reports the pointer's vertical place in the target (offsetY). */
static int
event_offset_y(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The place. */
	status = event_offset(realm, this_value, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the place is reported. */
	return 0;
}

/* Reports the buttons held (buttons: a bit for each, 1 the main one). */
static int
event_buttons(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the buttons are reported. */
	*result = vm_value_int32((int32_t)event->mouse.buttons);
	return 0;
}

/* Reports the button that changed (button: 0 is the main one). */
static int
event_button(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int button;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* A pointer event tells the button as it is; a mouse event of a movement, or none that changed, tells the main one. */
	button = event->mouse.button;
	if (event->interface != BIND_POINTER_EVENT && event->type != NULL) {
		if (button == -1 ||
		    vm_string_equal_ascii(event->type, "mousemove") ||
		    vm_string_equal_ascii(event->type, "mouseover") ||
		    vm_string_equal_ascii(event->type, "mouseout") ||
		    vm_string_equal_ascii(event->type, "mouseenter") ||
		    vm_string_equal_ascii(event->type, "mouseleave"))
			button = 0;
	}

	/* Succeeded: the button is reported. */
	*result = vm_value_int32(button);
	return 0;
}

/* Reports the other target of an enter, leave, over or out (relatedTarget), or null. */
static int
event_related_target(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the other target is reported. */
	*result = event->related;
	return 0;
}

/*
 * Reports the pointer's place in the layer of the event's target,
 * horizontally or vertically (layerX, layerY): the place in the document
 * less where the target's layer starts, rounded down to a whole number.
 * The place in the document stands for a target that is no element or has
 * no layer.
 */
static int
event_layer(
	struct vm_realm *realm,
	vm_value this_value,
	int vertical,
	vm_value *result)
{
	struct bind_event *event;
	struct bind_window *window;
	struct dom_node *node;
	double origin_x;
	double origin_y;
	double place;
	int found;
	int status;

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* The place in the document, unless the target's layer says more. */
	if (vertical)
		place = event->mouse.page_y;
	else
		place = event->mouse.page_x;

	/* The target, or its parent element for a text. */
	node = bind_node_of(event->target);
	if (node != NULL && node->type != DOM_ELEMENT)
		node = node->parent;
	if (node != NULL && node->type == DOM_ELEMENT) {
		window = bind_window_of(realm);
		status = bind_element_layer_origin(window, (struct dom_element *)node, &found, &origin_x, &origin_y);
		if (status != 0)
			return status;
		if (found) {
			if (vertical)
				place -= origin_y;
			else
				place -= origin_x;
		}
	}

	/* Whole pixels, kept inside a long. */
	place = floor(place);
	if (place < -2147483648.0)
		place = -2147483648.0;
	if (place > 2147483647.0)
		place = 2147483647.0;

	/* Succeeded: the place is reported. */
	*result = vm_value_int32((int32_t)place);
	return 0;
}

/* Reports the pointer's horizontal place in the target's layer (layerX). */
static int
event_layer_x(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The place. */
	status = event_layer(realm, this_value, 0, result);
	return status;
}

/* Reports the pointer's vertical place in the target's layer (layerY). */
static int
event_layer_y(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The place. */
	status = event_layer(realm, this_value, 1, result);
	return status;
}

/*
 * Reports the node a crossing leaves (fromElement) or enters (toElement),
 * or null: for an out or a leave the node left is the target and the node
 * entered the related one; for any other event it is the other way round.
 * A PointerEvent and a related object that is no node report null.
 */
static int
event_crossing(
	struct vm_realm *realm,
	vm_value this_value,
	int to,
	vm_value *result)
{
	struct bind_event *event;
	vm_value value;
	int out;
	int status;

	/* The event. */
	*result = VM_VALUE_NULL;
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;
	if (event->interface == BIND_POINTER_EVENT)
		return 0;

	/* An out or a leave leaves its target. */
	out = event->type != NULL && (vm_string_equal_ascii(event->type, "mouseout") || vm_string_equal_ascii(event->type, "mouseleave"));
	if (out != to)
		value = event->target;
	else
		value = event->related;

	/* Only a node is reported. */
	if (bind_node_of(value) != NULL)
		*result = value;

	/* Succeeded: the node is reported. */
	return 0;
}

/* Reports the node a crossing leaves (fromElement). */
static int
event_from_element(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = event_crossing(realm, this_value, 0, result);
	return status;
}

/* Reports the node a crossing enters (toElement). */
static int
event_to_element(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The node. */
	status = event_crossing(realm, this_value, 1, result);
	return status;
}

/* Initializes base Event fields after all argument conversions have succeeded. */
static int
event_init(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_string *type;
	int bubbles;
	int cancelable;
	int error;

	/* Branding must precede any user conversion of the required type. */
	*result = VM_VALUE_UNDEFINED;
	error = event_this(realm, this_value, &event);
	if (error != 0)
		return error;

	/* The legacy signature still requires its first argument. */
	if (count < 1U) {
		error = vm_throw_type_error(realm, "initEvent requires a type.");
		return error;
	}

	/* Converts the type before reading the Boolean arguments. */
	error = bind_to_atom(realm, args[0], 0, &type);
	if (error != 0)
		return error;

	/* Missing flags become false through the ordinary Boolean conversion. */
	bubbles = vm_to_boolean(js_argument(args, count, 1));
	cancelable = vm_to_boolean(js_argument(args, count, 2));

	/* The method body runs after conversion and cannot rewrite a dispatch in progress. */
	if (event->dispatching)
		return 0;

	/* Resets only the base Event state, retaining subclass data. */
	bind_event_initialize(realm->heap, event, type, bubbles, cancelable);

	/* Succeeded: the event may be dispatched with its newly initialized base fields. */
	return 0;
}

/* Initializes UI fields without publishing a partial conversion or changing an active event. */
static int
event_init_ui(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_string *type;
	vm_value view;
	int32_t detail;
	int bubbles;
	int cancelable;
	int error;

	/* The internal interface brand cannot be forged through an inherited prototype. */
	*result = VM_VALUE_UNDEFINED;
	error = event_ui_this(realm, this_value, &event);
	if (error != 0)
		return error;

	/* UI initialization also requires an event type. */
	if (count < 1U) {
		error = vm_throw_type_error(realm, "initUIEvent requires a type.");
		return error;
	}

	/* WebIDL argument conversion follows type, flags, nullable Window, then long detail. */
	error = bind_to_atom(realm, args[0], 0, &type);
	if (error != 0)
		return error;
	type = vm_string_fix(realm->heap, vm_value_cell(type));
	if (type == NULL)
		return ENOMEM;

	/* Boolean flags never invoke script conversion hooks. */
	bubbles = vm_to_boolean(js_argument(args, count, 1));
	cancelable = vm_to_boolean(js_argument(args, count, 2));

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &view);

	/* Only an actual Window global or null may become the stored view. */
	error = bind_event_window_value(realm, js_argument(args, count, 3), &view);
	if (error != 0)
		return error;

	/* The long detail uses the existing signed 32-bit WebIDL conversion. */
	error = vm_to_int32(realm, js_argument(args, count, 4), &detail);
	if (error != 0)
		return error;

	/* Reentrant conversion may have dispatched this same event before this point. */
	if (event->dispatching)
		return 0;

	/* Publishes all initialized fields together after fallible conversions. */
	bind_event_initialize(realm->heap, event, type, bubbles, cancelable);
	event->view = view;
	vm_heap_barrier_value(realm->heap, &event->cell, view);
	event->detail = vm_value_int32(detail);

	/* Succeeded: both base and UI fields describe the newly initialized event. */
	return 0;
}

/*
 * The prelude's side of initMessageEvent: the event, then the type, bubbles, cancelable, data, origin,
 * lastEventId, source and ports, which it converted.  An event being dispatched keeps its state.
 */
int
bind_event_init_message(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_string *type;
	struct vm_string *origin;
	struct vm_string *last_id;
	struct vm_cell *root;
	vm_value kept;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &kept);

	/* The receiver must be a genuine MessageEvent. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_event_this(realm, js_argument(args, count, 0), BIND_MESSAGE_EVENT, &event);
	if (status != 0)
		return status;

	/* The strings, the event kept while they are made. */
	root = vm_value_as_cell(js_argument(args, count, 0));
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	status = bind_to_atom(realm, js_argument(args, count, 1), 0, &type);
	if (status == 0)
		status = bind_to_string(realm, js_argument(args, count, 5), &origin);
	if (status == 0) {
		kept = vm_value_cell(origin);
		status = bind_to_string(realm, js_argument(args, count, 6), &last_id);
	}
	if (status == 0 && !event->dispatching) {
		bind_event_initialize(realm->heap, event, type, vm_to_boolean(js_argument(args, count, 2)), vm_to_boolean(js_argument(args, count, 3)));
		event->detail = js_argument(args, count, 4);
		vm_heap_barrier_value(realm->heap, &event->cell, event->detail);
		event->origin = origin;
		vm_heap_barrier(realm->heap, &event->cell, origin);
		event->last_event_id = last_id;
		vm_heap_barrier(realm->heap, &event->cell, last_id);
		event->source = js_argument(args, count, 7);
		vm_heap_barrier_value(realm->heap, &event->cell, event->source);
		event->ports = js_argument(args, count, 8);
		vm_heap_barrier_value(realm->heap, &event->cell, event->ports);
	}
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Succeeded: the event may be dispatched. */
	return 0;
}

/* Initializes a CustomEvent: the base fields and the detail, after every conversion has succeeded. */
static int
event_init_custom(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_string *type;
	vm_value detail;
	int bubbles;
	int cancelable;
	int error;

	/* The receiver must be a genuine CustomEvent. */
	*result = VM_VALUE_UNDEFINED;
	error = event_this(realm, this_value, &event);
	if (error != 0)
		return error;
	if (event->interface != BIND_CUSTOM_EVENT) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* A host without a published exception still cannot accept a false brand. */
		return EINVAL;
	}

	/* The type is required. */
	if (count < 1U) {
		error = vm_throw_type_error(realm, "initCustomEvent requires a type.");
		return error;
	}

	/* Converts the type, then the flags; a missing detail is null. */
	error = bind_to_atom(realm, args[0], 0, &type);
	if (error != 0)
		return error;
	bubbles = vm_to_boolean(js_argument(args, count, 1));
	cancelable = vm_to_boolean(js_argument(args, count, 2));
	detail = js_argument(args, count, 3);
	if (detail == VM_VALUE_UNDEFINED)
		detail = VM_VALUE_NULL;

	/* An event being dispatched keeps its state. */
	if (event->dispatching)
		return 0;

	/* Publishes the base fields and the detail together. */
	bind_event_initialize(realm->heap, event, type, bubbles, cancelable);
	event->detail = detail;
	vm_heap_barrier_value(realm->heap, &event->cell, detail);

	/* Succeeded: the event may be dispatched. */
	return 0;
}

/* Initializes a MouseEvent from the legacy positional arguments. */
static int
event_init_mouse(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct bind_listeners *listeners;
	struct vm_string *type;
	vm_value view;
	vm_value related;
	double client_x;
	double client_y;
	int32_t detail;
	int32_t button;
	int32_t screen_x;
	int32_t screen_y;
	int32_t place;
	int bubbles;
	int cancelable;
	int ctrl;
	int alt;
	int shift;
	int meta;
	int error;

	/* The receiver must be a genuine MouseEvent (or one derived from it). */
	*result = VM_VALUE_UNDEFINED;
	error = event_this(realm, this_value, &event);
	if (error != 0)
		return error;
	if (!bind_event_is_mouse(event->interface)) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* A host without a published exception still cannot accept a false brand. */
		return EINVAL;
	}

	/* The type is required. */
	if (count < 1U) {
		error = vm_throw_type_error(realm, "initMouseEvent requires a type.");
		return error;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &view);

	/* Converts the arguments in order before anything is stored. */
	error = bind_to_atom(realm, args[0], 0, &type);
	if (error != 0)
		return error;
	type = vm_string_fix(realm->heap, vm_value_cell(type));
	if (type == NULL)
		return ENOMEM;
	bubbles = vm_to_boolean(js_argument(args, count, 1));
	cancelable = vm_to_boolean(js_argument(args, count, 2));
	error = bind_event_window_value(realm, js_argument(args, count, 3), &view);
	if (error != 0)
		return error;
	error = vm_to_int32(realm, js_argument(args, count, 4), &detail);
	if (error != 0)
		return error;

	/* The screen place (arguments 5 and 6). */
	error = vm_to_int32(realm, js_argument(args, count, 5), &screen_x);
	if (error != 0)
		return error;
	error = vm_to_int32(realm, js_argument(args, count, 6), &screen_y);
	if (error != 0)
		return error;

	/* The client place becomes the page place too, as there is no scroll to add. */
	error = vm_to_int32(realm, js_argument(args, count, 7), &place);
	if (error != 0)
		return error;
	client_x = (double)place;
	error = vm_to_int32(realm, js_argument(args, count, 8), &place);
	if (error != 0)
		return error;
	client_y = (double)place;
	ctrl = vm_to_boolean(js_argument(args, count, 9));
	alt = vm_to_boolean(js_argument(args, count, 10));
	shift = vm_to_boolean(js_argument(args, count, 11));
	meta = vm_to_boolean(js_argument(args, count, 12));
	error = vm_to_int32(realm, js_argument(args, count, 13), &button);
	if (error != 0)
		return error;
	related = js_argument(args, count, 14);
	if (related != VM_VALUE_NULL && related != VM_VALUE_UNDEFINED) {
		error = bind_listeners_of(bind_window_of(realm), related, 0, &listeners);
		if (error == EINVAL) {
			error = vm_throw_type_error(realm, "Failed to execute 'initMouseEvent': relatedTarget is not of type EventTarget.");
			return error;
		}
		if (error != 0)
			return error;
	} else {
		related = VM_VALUE_NULL;
	}

	/* An event being dispatched keeps its state. */
	if (event->dispatching)
		return 0;

	/* Publishes the base, UI and pointer fields together. */
	bind_event_initialize(realm->heap, event, type, bubbles, cancelable);
	event->view = view;
	vm_heap_barrier_value(realm->heap, &event->cell, view);
	event->detail = vm_value_int32(detail);
	event->mouse.client_x = client_x;
	event->mouse.client_y = client_y;
	event->mouse.page_x = client_x;
	event->mouse.page_y = client_y;
	if (((uint32_t)button & 0xffffU) >= 0x8000U)
		event->mouse.button = (int)((uint32_t)button & 0xffffU) - 0x10000;
	else
		event->mouse.button = (int)((uint32_t)button & 0xffffU);
	event->mouse.buttons = 0U;
	event->screen_x = (double)screen_x;
	event->screen_y = (double)screen_y;
	event->related = related;
	vm_heap_barrier_value(realm->heap, &event->cell, related);
	event->mouse.modifiers = 0;
	if (shift)
		event->mouse.modifiers |= BIND_MOD_SHIFT;
	if (ctrl)
		event->mouse.modifiers |= BIND_MOD_CTRL;
	if (alt)
		event->mouse.modifiers |= BIND_MOD_ALT;
	if (meta)
		event->mouse.modifiers |= BIND_MOD_META;

	/* Succeeded: the event may be dispatched. */
	return 0;
}

/*
 * Initializes a KeyboardEvent from the legacy positional arguments (type,
 * bubbles, cancelable, view, key identifier, location, then the four
 * modifiers).  The key identifier is converted but the key stays as it
 * was; the other modifiers, the repeat and the detail are cleared.
 */
int
bind_event_init_keyboard(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_string *type;
	struct vm_string *identifier;
	vm_value view;
	uint32_t location;
	int bubbles;
	int cancelable;
	int ctrl;
	int alt;
	int shift;
	int meta;
	size_t mark;
	int error;

	/* The receiver must be a genuine KeyboardEvent. */
	*result = VM_VALUE_UNDEFINED;
	error = event_this(realm, this_value, &event);
	if (error != 0)
		return error;
	if (event->interface != BIND_KEYBOARD_EVENT) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* A host without a published exception still cannot accept a false brand. */
		return EINVAL;
	}

	/* The type is required. */
	if (count < 1U) {
		error = vm_throw_type_error(realm, "initKeyboardEvent requires a type.");
		return error;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &view);

	/* Converts the arguments in order before anything is stored. */
	error = bind_to_atom(realm, args[0], 0, &type);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	type = vm_string_fix(realm->heap, vm_value_cell(type));
	if (type == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	bubbles = vm_to_boolean(js_argument(args, count, 1));
	cancelable = vm_to_boolean(js_argument(args, count, 2));
	error = bind_event_window_value(realm, js_argument(args, count, 3), &view);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = bind_to_string(realm, js_argument(args, count, 4), &identifier);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = vm_to_uint32(realm, js_argument(args, count, 5), &location);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	ctrl = vm_to_boolean(js_argument(args, count, 6));
	alt = vm_to_boolean(js_argument(args, count, 7));
	shift = vm_to_boolean(js_argument(args, count, 8));
	meta = vm_to_boolean(js_argument(args, count, 9));

	/* An event being dispatched keeps its state. */
	if (event->dispatching)
		return vm_pin_return(realm->heap, mark, 0);

	/* Publishes the base, UI and key fields together. */
	bind_event_initialize(realm->heap, event, type, bubbles, cancelable);
	event->view = view;
	vm_heap_barrier_value(realm->heap, &event->cell, view);
	event->detail = vm_value_int32(0);
	event->location = location;
	event->repeat = 0;
	event->mouse.modifiers = 0;
	if (shift)
		event->mouse.modifiers |= BIND_MOD_SHIFT;
	if (ctrl)
		event->mouse.modifiers |= BIND_MOD_CTRL;
	if (alt)
		event->mouse.modifiers |= BIND_MOD_ALT;
	if (meta)
		event->mouse.modifiers |= BIND_MOD_META;

	/* Succeeded: the event may be dispatched. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports numerical detail only for a real UI-derived event. */
static int
event_ui_detail(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Custom payloads cannot be read through a borrowed UI detail accessor. */
	error = event_ui_this(realm, this_value, &event);
	if (error != 0)
		return error;

	/* Succeeded: detail contains the UI event's signed numerical value. */
	*result = event->detail;
	return 0;
}

/* Reports the actual retained Window global carried by a UI-derived event. */
static int
event_view(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A base or custom event cannot impersonate UI view through prototype changes. */
	error = event_ui_this(realm, this_value, &event);
	if (error != 0)
		return error;

	/* Succeeded: the traced view remains readable after its frame is removed. */
	*result = event->view;
	return 0;
}

/* Reports the device the event came from (sourceCapabilities): none is known. */
static int
event_source_capabilities(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a UI event has the attribute. */
	error = event_ui_this(realm, this_value, &event);
	if (error != 0)
		return error;

	/* Succeeded: no device is described. */
	*result = VM_VALUE_NULL;
	return 0;
}

/* Reports the legacy number of the button or key (which). */
static int
event_which(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	uint32_t number;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a UI event has the attribute. */
	error = event_ui_this(realm, this_value, &event);
	if (error != 0)
		return error;

	/* A mouse event's button counts from 1, a key event's is its key code, any other has none. */
	number = 0U;
	if (bind_event_is_mouse(event->interface))
		number = (uint32_t)(event->mouse.button + 1);
	else if (event->interface == BIND_KEYBOARD_EVENT)
		number = event->key_code;

	/* Succeeded: the number is reported. */
	*result = vm_value_number((double)number);
	return 0;
}

/* Reports the pointer's horizontal place on the screen (screenX). */
static int
event_screen_x(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the place is reported. */
	*result = vm_value_number(event_place(event, event->screen_x));
	return 0;
}

/* Reports the pointer's vertical place on the screen (screenY). */
static int
event_screen_y(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the place is reported. */
	*result = vm_value_number(event_place(event, event->screen_y));
	return 0;
}

/* Reports the pointer's horizontal movement since the last event (movementX). */
static int
event_movement_x(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the movement is reported. */
	*result = vm_value_int32(event->movement_x);
	return 0;
}

/* Reports the pointer's vertical movement since the last event (movementY). */
static int
event_movement_y(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MOUSE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the movement is reported. */
	*result = vm_value_int32(event->movement_y);
	return 0;
}

/* Identifies the implemented interfaces that actually inherit UIEvent state. */
static int
event_is_ui(
	int interface)
{
	/* These interface identities are fixed when bind_event_create allocates state. */
	switch (interface) {
	case BIND_UI_EVENT:
	case BIND_MOUSE_EVENT:
	case BIND_KEYBOARD_EVENT:
	case BIND_FOCUS_EVENT:
	case BIND_WHEEL_EVENT:
	case BIND_POINTER_EVENT:
		return 1;
	default:
		break;
	}

	/* Base, custom and message events have no UI-specific state. */
	return 0;
}

/* Brands UI receivers from their internal event interface, not their prototypes. */
static int
event_ui_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct bind_event **event)
{
	int is_ui;
	int error;

	/* Resolves the normal traced event state before applying the narrower UI brand. */
	error = event_this(realm, this_value, event);
	if (error != 0)
		return error;

	/* Forging UIEvent.prototype on a plain event does not change its native identity. */
	is_ui = event_is_ui((*event)->interface);
	if (!is_ui) {
		error = bind_throw_illegal(realm);
		if (error != 0)
			return error;

		/* A host without a published exception still cannot accept a false UI brand. */
		return EINVAL;
	}

	/* Succeeded: the receiver has actual UI-derived state. */
	return 0;
}

/*
 * Takes UIEventInit's members in the dictionary's order (detail, then
 * sourceCapabilities, then view) into a constructed UI-derived event; they
 * are converted before any is stored, so a failed conversion leaves the
 * defaults.
 */
static int
event_take_ui_init(
	struct vm_realm *realm,
	vm_value init,
	struct bind_event *event)
{
	vm_value value;
	vm_value view;
	int32_t detail;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &init);
	vm_pin_local(realm->heap, &value);
	vm_pin_local(realm->heap, &view);

	/* The detail, a long: a missing member is 0. */
	detail = 0;
	status = bind_get_option(realm, init, "detail", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present) {
		status = vm_to_int32(realm, value, &detail);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The source capabilities: only nothing can be given, as there is no InputDeviceCapabilities. */
	status = bind_get_option(realm, init, "sourceCapabilities", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present && value != VM_VALUE_NULL && value != VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "Failed to construct the event: The provided value is not of type 'InputDeviceCapabilities'.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The view: missing, undefined and null name no Window. */
	status = bind_get_option(realm, init, "view", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = bind_event_window_value(realm, value, &view);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the event carries its view and detail. */
	event->detail = vm_value_int32(detail);
	event->view = view;
	vm_heap_barrier_value(realm->heap, &event->cell, view);
	return vm_pin_return(realm->heap, mark, 0);
}

/* Converts a nullable Window by checking immutable own Document and global identity. */
int
bind_event_window_value(
	struct vm_realm *realm,
	vm_value given,
	vm_value *view)
{
	struct bind_window *window;
	int is_object;
	int error;

	/* Omitted and explicitly nullable arguments both name no view. */
	*view = VM_VALUE_NULL;
	if (given == VM_VALUE_NULL || given == VM_VALUE_UNDEFINED)
		return 0;

	/* The object must be a global belonging to the Document it owns. */
	is_object = vm_value_is_object(given);
	if (!is_object) {
		error = vm_throw_type_error(realm, "UIEvent view requires a Window or null.");
		return error;
	}

	/* The global object of a live window, found without running a getter. */
	window = bind_window_of_object(vm_object_of(given));
	if (window == NULL) {
		error = vm_throw_type_error(realm, "UIEvent view requires an actual Window.");
		return error;
	}

	/* Succeeded: storing this value retains the actual global and its traced owner. */
	*view = given;
	return 0;
}

/* Resets the DOM initialization fields while preserving subclass-specific payloads. */
void
bind_event_initialize(
	struct vm_heap *heap,
	struct bind_event *event,
	struct vm_string *type,
	int bubbles,
	int cancelable)
{
	/* Initialization clears dispatch-control history before making the event ready. */
	event->initialized = 1;
	event->stop = 0;
	event->stop_immediate = 0;
	event->canceled = 0;
	event->trusted = 0;
	event->target = VM_VALUE_NULL;
	event->target_override = VM_VALUE_EMPTY;
	event->type = type;
	vm_heap_barrier(heap, &event->cell, type);
	event->bubbles = bubbles;
	event->cancelable = cancelable;

	/* Succeeded: the base Event fields are ready for a fresh dispatch. */
	return;
}

/* Reports whether the event is composed: whether its path crosses out of a shadow tree. */
static int
event_composed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Every genuine Event subclass shares this native boolean state. */
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;
	*result = vm_value_boolean(event->composed);
	return 0;
}

/*
 * Reports the path of an event being dispatched as its current target sees it (composedPath()): the
 * items from the target up, without the ones in a closed shadow tree the current target is not in.
 */
static int
event_composed_path(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	unsigned char keep[(EVENT_PATH_MAX + 1U + 7U) / 8U];
	struct bind_event *event;
	vm_value path;
	vm_value list;
	struct vm_cell *list_root;
	uint32_t length;
	uint32_t index;
	uint32_t current;
	int level;
	int highest;
	int start;
	int bits;
	struct vm_object *made;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &path);
	path = VM_VALUE_EMPTY;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = event_this(realm, this_value, &event);
	if (status != 0)
		return status;
	path = vm_value_cell(event->path);
	if (path != VM_VALUE_EMPTY)
		path = vm_value_cell(vm_object_now(vm_object_of(path)));
	if (path == VM_VALUE_EMPTY || vm_object_of(path)->length == 0)
		return js_builtin_array(realm, NULL, 0, result);
	length = vm_object_now(vm_object_of(path))->length;
	if (length > EVENT_PATH_MAX + 1U)
		length = EVENT_PATH_MAX + 1U;

	current = 0;
	start = 0;
	for (index = length; index > 0; index--) {
		bits = event_path_closed(event, index - 1U);
		if ((bits & EVENT_PATH_CLOSED_ROOT) != 0)
			start++;
		if (vm_same_object(vm_object_elements(vm_object_now(vm_object_of(path)))[index - 1U], event->current_target)) {
			current = index - 1U;
			break;
		}
		if ((bits & EVENT_PATH_CLOSED_SLOT) != 0)
			start--;
	}
	memset(keep, 0, sizeof(keep));
	keep[current / 8U] |= (unsigned char)(1U << (current % 8U));

	level = start;
	highest = start;
	for (index = current; index > 0; index--) {
		bits = event_path_closed(event, index - 1U);
		if ((bits & EVENT_PATH_CLOSED_ROOT) != 0)
			level++;
		if (level <= highest)
			keep[(index - 1U) / 8U] |= (unsigned char)(1U << ((index - 1U) % 8U));
		if ((bits & EVENT_PATH_CLOSED_SLOT) != 0) {
			level--;
			if (level < highest)
				highest = level;
		}
	}
	level = start;
	highest = start;
	for (index = current + 1U; index < length; index++) {
		bits = event_path_closed(event, index);
		if ((bits & EVENT_PATH_CLOSED_SLOT) != 0)
			level++;
		if (level <= highest)
			keep[index / 8U] |= (unsigned char)(1U << (index % 8U));
		if ((bits & EVENT_PATH_CLOSED_ROOT) != 0) {
			level--;
			if (level < highest)
				highest = level;
		}
	}

	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	list = vm_value_cell(made);
	list_root = vm_value_as_cell(list);
	status = vm_heap_add_root(realm->heap, &list_root);
	if (status != 0)
		return status;
	for (index = 0; status == 0 && index < length; index++) {
		if ((keep[index / 8U] & (1U << (index % 8U))) == 0)
			continue;
		status = vm_object_define(realm->heap, vm_object_of(list), vm_value_int32((int32_t)vm_object_now(vm_object_of(list))->length), vm_object_elements(vm_object_now(vm_object_of(path)))[index], VM_PROPERTY_DEFAULT);
	}
	vm_heap_remove_root(realm->heap, &list_root);
	if (status != 0)
		return status;
	*result = list;
	return 0;
}

/* Reports a custom event's detail (detail). */
static int
event_detail(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_CUSTOM_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the detail is reported. */
	*result = event->detail;
	return 0;
}

/* Reports the data of a message (data). */
static int
event_message_data(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = bind_event_this(realm, this_value, BIND_MESSAGE_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the data is reported. */
	*result = event->detail;
	return 0;
}

/* Reports the origin of a message (origin). */
static int
event_message_origin(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = bind_event_this(realm, this_value, BIND_MESSAGE_EVENT, &event);
	if (status != 0)
		return status;
	if (event->origin == NULL) {
		status = bind_string(realm, "", result);
		if (status != 0)
			return status;
		return 0;
	}

	/* A stored origin is already owned by the event state. */
	*result = vm_value_cell(event->origin);
	return 0;
}

/* Reports a message's last event id (lastEventId). */
static int
event_message_last_id(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = bind_event_this(realm, this_value, BIND_MESSAGE_EVENT, &event);
	if (status != 0)
		return status;
	if (event->last_event_id == NULL) {
		status = bind_string(realm, "", result);
		if (status != 0)
			return status;
		return 0;
	}

	/* A stored id is already owned by the event state. */
	*result = vm_value_cell(event->last_event_id);
	return 0;
}

/* Reports the context that sent a message (source). */
static int
event_message_source(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	status = bind_event_this(realm, this_value, BIND_MESSAGE_EVENT, &event);
	if (status != 0)
		return status;
	*result = event->source;
	return 0;
}

/* Reports the ports transferred with a message (ports): a frozen array, the same one every time. */
static int
event_message_ports(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_object *list;
	vm_value array;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver must be a genuine MessageEvent. */
	status = bind_event_this(realm, this_value, BIND_MESSAGE_EVENT, &event);
	if (status != 0)
		return status;

	/* Keeps in a slot what is read after a call that may collect (the slot is emptied as it is pinned). */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	array = event->ports;

	/* A message with no port: an empty array, made when first asked for and kept on the event. */
	if (array == VM_VALUE_NULL) {
		status = js_builtin_array(realm, NULL, 0, &array);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* The event keeps it, so that the next reading gives the same one. */
		vm_write(realm->heap, &event->cell, &event->ports, array);
	}

	/* The array is the event's own, which no script has seen before this: it is frozen as it is first given out. */
	list = vm_object_now(vm_object_of(array));
	if ((list->flags & VM_OBJECT_NOT_EXTENSIBLE) == 0U) {
		status = js_builtin_freeze(realm, array);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the ports, which stay the event's. */
	*result = array;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Tells whether an event is one of the user's mouse that a disabled form control does not hear, nor what is around it. */
static int
event_stops_at_disabled(
	const struct bind_event *event)
{
	/* Only a trusted mouse event of these types ends below a disabled control. */
	if (!event->trusted || (event->interface != BIND_MOUSE_EVENT && event->interface != BIND_POINTER_EVENT))
		return 0;
	return vm_string_equal_ascii(event->type, "mousedown") ||
	    vm_string_equal_ascii(event->type, "mouseup") ||
	    vm_string_equal_ascii(event->type, "click") ||
	    vm_string_equal_ascii(event->type, "dblclick");
}

/*
 * Builds an event's path: the target, its ancestors (the slot of a node assigned to one, the host of a
 * shadow root for an event that is composed), and the window above a document (not for load).  An event
 * whose relatedTarget is the same as the target seen from the target's tree has no path to run
 * (*empty is set); a path stops below the node that is the relatedTarget seen from where it crosses
 * out of a shadow tree, and the user's press, release or click stops below a disabled form control.
 */
static int
event_build_path(
	struct bind_window *window,
	vm_value target,
	const struct bind_event *event,
	struct vm_object *path,
	int *empty)
{
	struct dom_node *node;
	struct dom_node *origin;
	struct dom_node *current;
	struct dom_node *related;
	struct dom_node *source;
	struct dom_node *parent;
	uint32_t length;
	int is_load;
	int stops;
	vm_value path_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	path_value = vm_value_cell(path);
	vm_pin_argument(window->realm->heap, &path_value);
	vm_pin_argument(window->realm->heap, &target);

	/* The target is the path's start. */
	*empty = 0;
	status = vm_object_define(window->realm->heap, vm_object_of(path_value), vm_value_int32(0), target, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* A target that is not a node has no ancestors. */
	origin = bind_node_of(target);
	if (origin == NULL)
		return vm_pin_return(window->realm->heap, mark, 0);

	/* A target that is its own relatedTarget (seen from its tree) is not reached at all. */
	related = bind_node_of(event->related);
	if (related != NULL && related != origin && dom_retarget(related, origin) == origin) {
		*empty = 1;
		return vm_pin_return(window->realm->heap, mark, 0);
	}

	/* A submit's button ends the path as the source of the other events does: the submit stays in the button's tree. */
	source = bind_surface_event_source(event);
	if (source == NULL)
		source = bind_node_of(event->submitter);

	/* The ancestors, nearest first. */
	stops = event_stops_at_disabled(event);
	node = origin;
	current = origin;
	length = 1;
	for (parent = dom_event_parent(node, origin, event->composed); parent != NULL && length < EVENT_PATH_MAX; parent = dom_event_parent(node, origin, event->composed)) {
		/* Out of the tree of the target, a node that is the relatedTarget (or retargeted source) ends the path. */
		if (!dom_shadow_including_ancestor(dom_tree_root(current), parent)) {
			if (related != NULL && dom_retarget(related, parent) == parent)
				break;
			if (source != NULL && dom_retarget(source, parent) == parent)
				break;
			current = parent;
		}

		/* A disabled form control and what is around it do not hear the user's press, release or click (a fieldset does). */
		if (stops &&
		    parent->type == DOM_ELEMENT &&
		    ((const struct dom_element *)parent)->tag != DOM_TAG_FIELDSET &&
		    dom_element_disabled((const struct dom_element *)parent))
			break;
		status = bind_array_push_node(window, vm_object_of(path_value), parent);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
		node = parent;
		length++;
	}

	/* Above the document is the window, except for a load event. */
	is_load = vm_string_equal_ascii(event->type, "load");
	if (node->type != DOM_DOCUMENT || is_load)
		return vm_pin_return(window->realm->heap, mark, 0);
	status = vm_object_define(window->realm->heap, vm_object_of(path_value), vm_value_int32((int32_t)vm_object_now(vm_object_of(path_value))->length), vm_value_cell(window->realm->global), VM_PROPERTY_DEFAULT);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the path is built. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Makes the target and the relatedTarget each item of the path sees: the ones of the event, retargeted
 * against the item (as the same array indexes as the path).
 */
static int
event_retargets(
	struct bind_window *window,
	vm_value target,
	const struct bind_event *event,
	const struct vm_object *path,
	struct vm_object *targets,
	struct vm_object *relateds)
{
	struct dom_node *origin;
	struct dom_node *related;
	struct dom_node *item;
	vm_value global;
	vm_value wrapped;
	uint32_t index;
	vm_value targets_value;
	vm_value relateds_value;
	vm_value path_value;
	size_t mark;
	int status;

	/* The object in use: the caller may have one that was replaced. */
	path = vm_const_object_now(path);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &global);
	path_value = vm_value_cell(path);
	vm_pin_argument(window->realm->heap, &path_value);
	relateds_value = vm_value_cell(relateds);
	vm_pin_argument(window->realm->heap, &relateds_value);
	targets_value = vm_value_cell(targets);
	vm_pin_argument(window->realm->heap, &targets_value);
	vm_pin_local(window->realm->heap, &wrapped);

	/* An event of a target that is not a node, or of the window's load, is not retargeted. */
	origin = bind_node_of(target);
	related = bind_node_of(event->related);
	global = vm_value_cell(window->realm->global);
	for (index = 0; index < vm_object_of(path_value)->length; index++) {
		item = bind_node_of(vm_object_elements(vm_const_object_now(vm_object_of(path_value)))[index]);
		if (item == NULL && vm_same_object(vm_object_elements(vm_const_object_now(vm_object_of(path_value)))[index], global))
			item = &window->document->node;

		/* The target. */
		wrapped = event->target;
		if (item != NULL && origin != NULL && event->target_override == VM_VALUE_EMPTY) {
			status = bind_wrap(window, dom_retarget(origin, item), &wrapped);
			if (status != 0)
				return vm_pin_return(window->realm->heap, mark, status);
		}
		status = vm_object_define(window->realm->heap, vm_object_of(targets_value), vm_value_int32((int32_t)index), wrapped, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);

		/* The relatedTarget. */
		wrapped = event->related;
		if (item != NULL && related != NULL) {
			status = bind_wrap(window, dom_retarget(related, item), &wrapped);
			if (status != 0)
				return vm_pin_return(window->realm->heap, mark, status);
		}
		status = vm_object_define(window->realm->heap, vm_object_of(relateds_value), vm_value_int32((int32_t)index), wrapped, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* Succeeded: the retargeted values are made. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Makes the closed-tree bits of the items of a path (EVENT_PATH_CLOSED_*): *closed is NULL when no
 * item has any, and otherwise an array with a number for each item.
 */
static int
event_closed_bits(
	struct bind_window *window,
	const struct vm_object *path,
	struct vm_object **closed)
{
	struct dom_shadow_root *shadow;
	struct dom_node *node;
	struct dom_node *below;
	struct dom_element *slot;
	uint32_t index;
	int32_t bits;
	vm_value path_value;
	vm_value list;
	struct vm_object *made;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	path_value = vm_value_cell(path);
	vm_pin_argument(window->realm->heap, &path_value);
	vm_pin_local(window->realm->heap, &list);

	/* The array in use, and no list until an item has a bit. */
	path_value = vm_value_cell(vm_const_object_now(vm_object_of(path_value)));
	*closed = NULL;
	list = VM_VALUE_EMPTY;
	status = 0;
	for (index = 0; status == 0 && index < vm_object_of(path_value)->length; index++) {
		bits = 0;
		node = bind_node_of(vm_object_elements(vm_const_object_now(vm_object_of(path_value)))[index]);
		shadow = dom_shadow_of(node);
		if (shadow != NULL && shadow->closed)
			bits |= EVENT_PATH_CLOSED_ROOT;
		below = index > 0 ? bind_node_of(vm_object_elements(vm_const_object_now(vm_object_of(path_value)))[index - 1U]) : NULL;
		slot = below != NULL && dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT) ? dom_slot_of(below) : NULL;
		if (slot != NULL && &slot->node == node) {
			shadow = dom_shadow_of(dom_tree_root(node));
			if (shadow != NULL && shadow->closed)
				bits |= EVENT_PATH_CLOSED_SLOT;
		}
		if (bits == 0 && list == VM_VALUE_EMPTY)
			continue;
		if (list == VM_VALUE_EMPTY) {
			status = bind_array_create(window->realm, &made);
			if (status != 0)
				break;
			list = vm_value_cell(made);
		}
		while (status == 0 && vm_object_of(list)->length < index)
			status = vm_object_define(window->realm->heap, vm_object_of(list), vm_value_int32((int32_t)vm_object_of(list)->length), vm_value_int32(0), VM_PROPERTY_DEFAULT);
		if (status == 0)
			status = vm_object_define(window->realm->heap, vm_object_of(list), vm_value_int32((int32_t)index), vm_value_int32(bits), VM_PROPERTY_DEFAULT);
	}

	/* The list, where it is now. */
	if (status == 0 && list != VM_VALUE_EMPTY)
		*closed = vm_object_of(list);

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	return status;
}

/* Reports the closed-tree bits of an item of the path of an event being dispatched. */
static int
event_path_closed(
	const struct bind_event *event,
	uint32_t index)
{
	if (event->path_closed == NULL || index >= vm_object_now(event->path_closed)->length)
		return 0;
	return vm_value_as_int32(vm_object_elements(vm_object_now(event->path_closed))[index]);
}

/* Recognizes the HTML legacy error handler using actual event and current Window identity. */
static int
event_is_window_error(
	struct bind_window *window,
	vm_value current,
	const struct bind_event *event,
	int handler)
{
	vm_value global;
	int error_type;

	/* Ordinary listeners, element handlers and other event interfaces keep normal semantics. */
	global = vm_value_cell(window->realm->global);
	if (!handler ||
	    !vm_same_object(current, global) ||
	    event->interface != BIND_ERROR_EVENT)
		return 0;

	/* Only the exact error event type invokes Window.onerror's legacy signature. */
	error_type = vm_string_equal_ascii(event->type, "error");
	if (!error_type)
		return 0;

	/* Succeeded: dispatch supplies five arguments and true cancellation. */
	return 1;
}

/*
 * Finds the type whose listeners a target runs for an event: a trusted event
 * of a type with a legacy type (mousewheel for wheel, webkitTransitionEnd
 * for transitionend and the like) runs the target's listeners of the legacy
 * type, as that type, when the target has no listener of the event's own
 * type and has one of the legacy type; any other event runs its own type's.
 */
static int
event_legacy_type(
	struct bind_window *window,
	vm_value current,
	const struct bind_event *event,
	struct vm_string **type)
{
	struct bind_listeners *listeners;
	struct vm_string *legacy;
	size_t index;
	int own;
	int older;
	size_t mark;
	int status;

	/* The event's own type, unless it is a trusted event of a type with a legacy type. */
	*type = event->type;
	if (!event->trusted)
		return 0;
	for (index = 0; event_legacy_types[index].type != NULL; index++) {
		if (vm_string_equal_ascii(event->type, event_legacy_types[index].type))
			break;
	}
	if (event_legacy_types[index].type == NULL)
		return 0;
	legacy = vm_atom_from_ascii(window->realm->heap, event_legacy_types[index].legacy);
	if (legacy == NULL)
		return ENOMEM;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_argument(window->realm->heap, &current);

	/* Both handler attributes become listeners first, so that an uncompiled one counts. */
	status = bind_handler_prepare(window, current, event->type);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	status = bind_handler_prepare(window, current, legacy);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Which of the two types the target listens to (a null handler is no listener). */
	status = bind_listeners_of(window, current, 0, &listeners);
	if (status == EINVAL || listeners == NULL)
		return vm_pin_return(window->realm->heap, mark, 0);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	own = 0;
	older = 0;
	for (index = 0; index < listeners->count; index++) {
		if (listeners->items[index].callback == VM_VALUE_NULL)
			continue;
		if (listeners->items[index].type == event->type)
			own = 1;
		if (listeners->items[index].type == legacy)
			older = 1;
	}

	/* Succeeded: the legacy type only when the target has no listener of the event's own. */
	if (!own && older)
		*type = legacy;
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Tells whether a target the event bubbles to is a form that ends its way up: a submit or a reset, whoever made
 * it, belongs to the form it was sent to and not to one around that form, as other browsers have it.
 */
static int
event_form_stops(
	const struct bind_event *event,
	vm_value current)
{
	const struct dom_node *node;
	int is_form;
	int is_submit;
	int is_reset;

	/* Only an HTML form does. */
	node = bind_node_of(current);
	if (node == NULL)
		return 0;
	is_form = dom_element_is(node, DOM_NS_HTML, DOM_TAG_FORM);
	if (!is_form)
		return 0;

	/* And only to the two events of a form. */
	is_submit = vm_string_equal_ascii(event->type, "submit");
	if (is_submit)
		return 1;
	is_reset = vm_string_equal_ascii(event->type, "reset");
	if (is_reset)
		return 1;

	/* Any other event goes on. */
	return 0;
}

/* Runs the listeners of one target of the path, of the kinds a phase invokes (handlers are of the bubble kind). */
static int
event_invoke(
	struct vm_cover cover,
	struct bind_window *window,
	vm_value current,
	vm_value event_value,
	int phase,
	unsigned kinds)
{
	struct bind_event *event;
	struct bind_listeners *listeners;
	struct bind_listener *listener;
	vm_value snapshot;
	struct vm_cell *snapshot_root;
	struct vm_realm *incumbent;
	struct vm_string *own_type;
	struct vm_string *type;
	vm_value callback;
	vm_value kept_own_type;
	vm_value kept_incumbent;
	vm_value returned;
	size_t index;
	size_t found;
	uint64_t cutoff;
	uint32_t item;
	int capture;
	int handler;
	int legacy_error;
	int passive;
	int present;
	struct vm_object *made;
	size_t mark;
	int status;

	/* A stopped event reaches no further target. */
	event = bind_event_of(event_value);
	if (event->stop)
		return 0;
	event->current_target = current;
	vm_heap_barrier_value(window->realm->heap, &event->cell, current);
	event->phase = phase;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_argument(window->realm->heap, &current);
	vm_pin_argument(window->realm->heap, &event_value);
	vm_pin_local(window->realm->heap, &kept_incumbent);
	vm_pin_local(window->realm->heap, &kept_own_type);
	vm_pin_local(window->realm->heap, &returned);
	vm_pin_local(window->realm->heap, &snapshot);

	/* A handler attribute (onclick="...") becomes the target's handler before the listeners run. */
	if ((kinds & EVENT_INVOKE_BUBBLE) != 0) {
		status = bind_handler_prepare(window, current, event->type);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* The type whose listeners run here, which the event says while they run. */
	status = event_legacy_type(window, current, event, &type);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The listeners of that type and the phase's kind as they are now (ones added while they run wait). */
	status = bind_listeners_of(window, current, 0, &listeners);
	if (status == EINVAL || listeners == NULL)
		return vm_pin_return(window->realm->heap, mark, 0);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	/* Any listener added (or removed and re-added) from this point on gets a sequence >= cutoff and is skipped here. */
	cutoff = listeners->next_sequence;
	own_type = event->type;
	vm_keep(&kept_own_type, own_type);
	event->type = type;
	vm_heap_barrier(window->realm->heap, &event->cell, type);
	status = bind_array_create(window->realm, &made);
	if (status != 0) {
		event->type = own_type;
		vm_heap_barrier(window->realm->heap, &event->cell, own_type);
		return vm_pin_return(window->realm->heap, mark, status);
	}
	snapshot = vm_value_cell(made);
	snapshot_root = vm_value_as_cell(snapshot);
	status = vm_heap_add_root(window->realm->heap, &snapshot_root);
	if (status != 0) {
		event->type = own_type;
		vm_heap_barrier(window->realm->heap, &event->cell, own_type);
		return vm_pin_return(window->realm->heap, mark, status);
	}
	for (index = 0; status == 0 && index < listeners->count; index++) {
		listener = &listeners->items[index];
		if (listener->type != event->type)
			continue;
		if (listener->capture && (kinds & EVENT_INVOKE_CAPTURE) == 0)
			continue;
		if (!listener->capture && (kinds & EVENT_INVOKE_BUBBLE) == 0)
			continue;
		if (listener->callback == VM_VALUE_NULL)
			continue;

		/* Each is kept as its callback and whether it is a handler. */
		status = vm_object_define(window->realm->heap, vm_object_of(snapshot), vm_value_int32((int32_t)vm_object_now(vm_object_of(snapshot))->length), listener->callback, VM_PROPERTY_DEFAULT);
		if (status == 0)
			status = vm_object_define(window->realm->heap, vm_object_of(snapshot), vm_value_int32((int32_t)vm_object_now(vm_object_of(snapshot))->length), vm_value_boolean(listener->handler), VM_PROPERTY_DEFAULT);
	}

	/* The copy may have run out of memory. */
	if (status != 0)
		goto cleanup;

	/* Each one that is still there, in order, until a listener stops the event at once. */
	capture = 0;
	if ((kinds & EVENT_INVOKE_CAPTURE) != 0)
		capture = 1;
	for (item = 0; item + 1U < vm_object_now(vm_object_of(snapshot))->length && !event->stop_immediate; item += 2U) {
		callback = vm_object_elements(vm_object_now(vm_object_of(snapshot)))[item];
		handler = 0;
		if (vm_object_elements(vm_object_now(vm_object_of(snapshot)))[item + 1U] == VM_VALUE_TRUE)
			handler = 1;

		/* A listener removed by an earlier one does not run; a once listener is removed before it runs. */
		if (handler) {
			/* An event handler invokes the current value in its slot, compiling an updated attribute if needed. */
			status = bind_handler_prepare(window, current, event->type);
			if (status != 0)
				goto cleanup;
			status = bind_listeners_of(window, current, 0, &listeners);
			if (status != 0)
				goto cleanup;
			present = bind_listeners_find_handler(listeners, event->type, &found);
			if (!present)
				continue;

			/* A handler cleared and re-added during this invocation does not run in it. */
			if (listeners->items[found].sequence >= cutoff)
				continue;
			callback = listeners->items[found].callback;
			if (callback == VM_VALUE_NULL)
				continue;
		} else {
			status = bind_listeners_of(window, current, 0, &listeners);
			if (status != 0)
				goto cleanup;
			present = bind_listeners_find(listeners, event->type, callback, capture, handler, &found);
			if (!present)
				continue;

			/* A listener removed and added again during this invocation does not run in it. */
			if (listeners->items[found].sequence >= cutoff)
				continue;
		}
		incumbent = listeners->items[found].incumbent;
		passive = listeners->items[found].passive == 1;
		if (listeners->items[found].once)
			bind_listeners_remove(listeners, found);

		/* A handler set to an object that cannot be called does nothing. */
		if (handler && !vm_value_is_callable(callback))
			continue;

		/* Window's ErrorEvent handler uses its legacy five arguments and true cancellation. */
		kept_incumbent = VM_VALUE_EMPTY;
		if (incumbent != NULL && incumbent->managed)
			vm_keep(&kept_incumbent, incumbent);
		legacy_error = event_is_window_error(window, current, event, handler);
		event->passive_call = passive;
		status = event_call_listener(cover, window, callback, incumbent, current, event_value, legacy_error, &returned);
		event->passive_call = 0;
		if (status != 0)
			goto cleanup;

		/* Ordinary handlers retain false cancellation; addEventListener return values never cancel. */
		if (handler && event->cancelable) {
			/* Select the legacy inversion only for this actual Window ErrorEvent handler. */
			if (legacy_error) {
				/* Only the Boolean true suppresses the legacy default report. */
				if (returned == VM_VALUE_TRUE)
					event->canceled = 1;
			} else if (returned == VM_VALUE_FALSE) {
				event->canceled = 1;
			}
		}
	}

	/* The detached callback snapshot no longer spans user code, and the event says its own type again. */
cleanup:
	vm_heap_remove_root(window->realm->heap, &snapshot_root);
	event->type = own_type;
	vm_heap_barrier(window->realm->heap, &event->cell, own_type);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* Succeeded: the target's listeners have run. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Reports the window whose event (window.event) a listener function sees: the one of the function's realm, else the
 * dispatching window.  A window that is gone or of another heap leaves it to the dispatching one.
 */
static struct bind_window *
event_listener_window(
	struct bind_window *window,
	vm_value method)
{
	struct vm_function *function;
	struct bind_window *owner;

	/* Only an ordinary function knows its realm. */
	if (!vm_value_is_object(method) || vm_value_as_cell(method)->type != &vm_function_type)
		return window;
	function = vm_function_of(method);
	if (function->realm == NULL)
		return window;

	/* A window that is gone, retired or of another heap is left out. */
	owner = bind_window_of(function->realm);
	if (owner == NULL || owner->detached || owner->realm->heap != window->realm->heap)
		return window;

	/* Succeeded: the function's window. */
	return owner;
}

/* Calls a listener (a function, or an object's handleEvent) with the event; an exception is reported. */
static int
event_call_listener(
	struct vm_cover cover,
	struct bind_window *window,
	vm_value callback,
	struct vm_realm *incumbent,
	vm_value current,
	vm_value event_value,
	int legacy_error,
	vm_value *returned)
{
	struct vm_realm *realm;
	vm_value method;
	vm_value key;
	vm_value this_value;
	vm_value arguments[5];
	struct bind_event *event;
	struct vm_string *empty;
	struct vm_incumbent_saved saved;
	vm_value kept_holder;
	vm_value saved_event;
	struct bind_window *holder;
	struct dom_node *node;
	unsigned argument_count;
	int callable;
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 5U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 5U);
	vm_pin_argument(window->realm->heap, &callback);
	vm_pin_argument(window->realm->heap, &current);
	vm_pin_argument(window->realm->heap, &event_value);
	vm_pin_local(window->realm->heap, &kept_holder);
	vm_pin_local(window->realm->heap, &method);
	vm_pin_local(window->realm->heap, &saved_event);
	vm_pin_local(window->realm->heap, &this_value);

	/* A function is called with the current target as this. */
	*returned = VM_VALUE_UNDEFINED;
	realm = window->realm;
	if (incumbent != NULL)
		vm_incumbent_enter(realm->heap, incumbent, &saved);
	method = callback;
	this_value = current;
	callable = vm_value_is_callable(callback);

	/* An object's handleEvent is called with the object as this. */
	status = 0;
	if (!callable) {
		key = vm_key_from_ascii(realm->heap, "handleEvent");
		if (key == VM_VALUE_EMPTY) {
			if (incumbent != NULL)
				vm_incumbent_leave(realm->heap, &saved);
			return vm_pin_return(window->realm->heap, mark, ENOMEM);
		}
		status = vm_get(realm, callback, key, &method);
		this_value = callback;
		if (status == 0) {
			callable = vm_value_is_callable(method);
			if (!callable)
				status = vm_throw_type_error(realm, "The listener's handleEvent is not a function.");
		}
	}

	/* A normal listener receives the event; only a Window error handler receives payload values. */
	arguments[0] = event_value;
	argument_count = 1;
	if (status == 0 && legacy_error) {
		event = bind_event_of(event_value);
		empty = vm_atom_from_ascii(realm->heap, "");
		if (empty == NULL) {
			if (incumbent != NULL)
				vm_incumbent_leave(realm->heap, &saved);
			return vm_pin_return(window->realm->heap, mark, ENOMEM);
		}
		arguments[0] = vm_value_cell(empty);
		arguments[1] = vm_value_cell(empty);

		/* Native payloads override the empty defaults without consulting event expandos. */
		if (event->error_message != NULL)
			arguments[0] = vm_value_cell(event->error_message);

		/* The source string is separately retained by the event. */
		if (event->error_filename != NULL)
			arguments[1] = vm_value_cell(event->error_filename);

		/* Numeric positions and the arbitrary error retain their native payload values. */
		arguments[2] = vm_value_number((double)event->error_line);
		arguments[3] = vm_value_number((double)event->error_column);
		arguments[4] = event->detail;
		argument_count = 5;
	}

	/*
	 * Call with the exact native argument list after all defaults are ready.  While the listener runs the event
	 * of the window of the listener function's realm is this one, unless the target is in a shadow tree, whose
	 * listeners do not see it.
	 */
	if (status == 0) {
		holder = event_listener_window(window, method);
		if (holder->realm->managed)
			vm_keep(&kept_holder, holder->realm);
		saved_event = vm_value_cell(holder->current_event);
		node = bind_node_of(current);
		if (node == NULL || dom_shadow_of(dom_tree_root(node)) == NULL)
			holder->current_event = vm_value_as_cell(event_value);
		status = vm_function_call_covered(cover, realm, &method, &this_value, arguments, argument_count, returned);
		holder->current_event = vm_value_as_cell(saved_event);
	}
	if (incumbent != NULL)
		vm_incumbent_leave(realm->heap, &saved);

	/*
	 * An exception or an error the engine could not report is said and the
	 * dispatch goes on; a failed listener cancels nothing.  Running out of
	 * memory or a request to end stops the dispatch.
	 */
	if (status != 0)
		*returned = VM_VALUE_UNDEFINED;
	status = bind_callback_status(window, status, "an event listener");
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);

	/* The microtasks run after each listener when no script of the agent (any frame's) is running. */
	if (vm_script_depth(realm->heap) == 0) {
		status = bind_checkpoint_covered(cover, window);
		if (status != 0)
			return vm_pin_return(window->realm->heap, mark, status);
	}

	/* Succeeded: the listener has run. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Makes and dispatches a trusted event of an interface at a node, or at the window for NULL. */
static int
event_fire_covered(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_node *target,
	int interface,
	const char *type,
	unsigned flags,
	const struct bind_mouse *mouse,
	vm_value related,
	int *canceled)
{
	struct vm_heap *heap;
	struct bind_event *event;
	vm_value event_value;
	vm_value target_value;
	vm_value kept_realm;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &event_value);
	vm_pin_argument(heap, &related);
	vm_pin_local(heap, &target_value);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The event and its target. */
	*canceled = 0;
	status = bind_event_prepare(window, target, interface, type, flags, &event_value, &target_value, &event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The pointer and the count of the clicks, for a mouse event. */
	if (mouse != NULL) {
		bind_event_set_mouse(window, event, mouse);
		event->detail = vm_value_int32(mouse->detail);
	}
	event->related = related;
	vm_heap_barrier_value(heap, &event->cell, related);

	/* The dispatch. */
	status = bind_dispatch_covered(cover, window, target_value, event_value, canceled);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the event is dispatched. */
	return vm_pin_return(heap, mark, 0);
}
