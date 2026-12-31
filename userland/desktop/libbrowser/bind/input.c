/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The events of the user's input besides the mouse's (ws074-p056):
 * KeyboardEvent (key, code, repeat, the modifiers, and the legacy keyCode
 * and which that many pages still read), WheelEvent (a MouseEvent with the
 * distances), FocusEvent, the modifiers' getters MouseEvent shares, and the
 * functions the page fires them with.
 *
 * The key and the code are the DOM's names ("a" and "KeyA", "Enter"): the
 * program around the engine turns its keyboard's codes into them, so the
 * page sees the same names whatever the keyboard.
 */

#include "bind/internal.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/*
 * A key's legacy number (KeyboardEvent.keyCode) by its code, for the keys
 * whose number is not a letter's or a digit's.
 */
struct input_key_number {
	const char *code;
	int number;
};

/* A modifier's name (getModifierState) and its flag. */
struct input_modifier_name {
	const char *name;
	unsigned flag;
};

static int input_key_code(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_key_key(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_key_repeat(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_key_location(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_key_composing(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_key_number(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_key_char(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_delta_x(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_delta_y(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_delta_z(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_delta_mode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_wheel_delta_x(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_wheel_delta_y(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_wheel_delta(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_momentum(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_wheel_legacy(struct vm_realm *realm, vm_value this_value, int which, vm_value *result);
static int32_t input_wheel_from_delta(double delta);
static double input_delta_from_wheel(int32_t wheel);
static int input_init_long(struct vm_realm *realm, vm_value init, const char *name, int32_t *number);
static int input_related_target(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_construct_keyboard(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_construct_wheel(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_construct_focus(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_key_shift_key(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_key_ctrl_key(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_key_alt_key(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_key_meta_key(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_event_this(struct vm_realm *realm, vm_value this_value, int interface, struct bind_event **event);
static int input_modifier(struct vm_realm *realm, vm_value this_value, int interface, unsigned modifier, vm_value *result);
static int input_modifier_state(struct vm_realm *realm, vm_value this_value, int keyboard, const vm_value *args, unsigned count, vm_value *result);
static int input_get_modifier_state(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int input_init_string(struct vm_realm *realm, vm_value init, const char *name, struct vm_string **string);
static int input_init_finite(struct vm_realm *realm, vm_value init, const char *name, double *number);
static int input_init_unsigned(struct vm_realm *realm, vm_value init, const char *name, uint32_t *number);
static int input_string_code(const struct vm_string *code);
static uint32_t input_code_location(const char *code);

/*
 * The legacy numbers of the named keys, by code.  The table is constant
 * for the life of the program and ends with a NULL code.
 */
static const struct input_key_number input_key_numbers[] = {
	{ "Backspace", 8 },
	{ "Tab", 9 },
	{ "Enter", 13 },
	{ "NumpadEnter", 13 },
	{ "ShiftLeft", 16 },
	{ "ShiftRight", 16 },
	{ "ControlLeft", 17 },
	{ "ControlRight", 17 },
	{ "AltLeft", 18 },
	{ "AltRight", 18 },
	{ "CapsLock", 20 },
	{ "Escape", 27 },
	{ "Space", 32 },
	{ "PageUp", 33 },
	{ "PageDown", 34 },
	{ "End", 35 },
	{ "Home", 36 },
	{ "ArrowLeft", 37 },
	{ "ArrowUp", 38 },
	{ "ArrowRight", 39 },
	{ "ArrowDown", 40 },
	{ "Insert", 45 },
	{ "Delete", 46 },
	{ "MetaLeft", 91 },
	{ "MetaRight", 92 },
	{ "NumpadMultiply", 106 },
	{ "F1", 112 },
	{ "F2", 113 },
	{ "F3", 114 },
	{ "F4", 115 },
	{ "F5", 116 },
	{ "F6", 117 },
	{ "F7", 118 },
	{ "F8", 119 },
	{ "F9", 120 },
	{ "F10", 121 },
	{ "F11", 122 },
	{ "F12", 123 },
	{ "Semicolon", 186 },
	{ "Equal", 187 },
	{ "Comma", 188 },
	{ "Minus", 189 },
	{ "Period", 190 },
	{ "Slash", 191 },
	{ "Backquote", 192 },
	{ "BracketLeft", 219 },
	{ "Backslash", 220 },
	{ "BracketRight", 221 },
	{ "Quote", 222 },
	{ NULL, 0 }
};

/*
 * The attributes of KeyboardEvent.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute keyboard_event_attributes[] = {
	{ "key", input_key_key, NULL },
	{ "code", input_key_code, NULL },
	{ "repeat", input_key_repeat, NULL },
	{ "location", input_key_location, NULL },
	{ "isComposing", input_key_composing, NULL },
	{ "charCode", input_key_char, NULL },
	{ "keyCode", input_key_number, NULL },
	{ "shiftKey", input_key_shift_key, NULL },
	{ "ctrlKey", input_key_ctrl_key, NULL },
	{ "altKey", input_key_alt_key, NULL },
	{ "metaKey", input_key_meta_key, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The names getModifierState answers to, and the flag each reads.  The
 * table is constant for the life of the program and ends with a NULL name.
 */
static const struct input_modifier_name input_modifier_names[] = {
	{ "Alt", BIND_MOD_ALT },
	{ "AltGraph", BIND_MOD_ALTGRAPH },
	{ "CapsLock", BIND_MOD_CAPSLOCK },
	{ "Control", BIND_MOD_CTRL },
	{ "Fn", BIND_MOD_FN },
	{ "Meta", BIND_MOD_META },
	{ "NumLock", BIND_MOD_NUMLOCK },
	{ "ScrollLock", BIND_MOD_SCROLLLOCK },
	{ "Shift", BIND_MOD_SHIFT },
	{ "Symbol", BIND_MOD_SYMBOL },
	{ "Accel", BIND_MOD_CTRL },
	{ NULL, 0U }
};

/*
 * The operations of KeyboardEvent.  The table is constant for the life of
 * the program.
 */
static const struct bind_operation keyboard_event_operations[] = {
	{ "getModifierState", 1, input_get_modifier_state },
	{ "initKeyboardEvent", 1, bind_event_init_keyboard },
	{ NULL, 0, NULL }
};

/*
 * The constants of KeyboardEvent: the locations of a key.  The table is
 * constant for the life of the program.
 */
static const struct bind_constant keyboard_event_constants[] = {
	{ "DOM_KEY_LOCATION_STANDARD", 0 },
	{ "DOM_KEY_LOCATION_LEFT", 1 },
	{ "DOM_KEY_LOCATION_RIGHT", 2 },
	{ "DOM_KEY_LOCATION_NUMPAD", 3 },
	{ NULL, 0 }
};

/*
 * The KeyboardEvent interface.
 */
const struct bind_interface bind_keyboard_event_interface = {
	"KeyboardEvent", BIND_UI_EVENT, 1, input_construct_keyboard, keyboard_event_attributes, keyboard_event_operations, keyboard_event_constants
};

/*
 * The attributes of FocusEvent.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute focus_event_attributes[] = {
	{ "relatedTarget", input_related_target, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The FocusEvent interface.
 */
const struct bind_interface bind_focus_event_interface = {
	"FocusEvent", BIND_UI_EVENT, 1, input_construct_focus, focus_event_attributes, NULL, NULL
};

/*
 * The attributes of WheelEvent: the distances and the unit they are in, then
 * the legacy distances and whether the turn is a fling's.
 * The table is constant for the life of the program.
 */
static const struct bind_attribute wheel_event_attributes[] = {
	{ "deltaX", input_delta_x, NULL },
	{ "deltaY", input_delta_y, NULL },
	{ "deltaZ", input_delta_z, NULL },
	{ "deltaMode", input_delta_mode, NULL },
	{ "wheelDeltaX", input_wheel_delta_x, NULL },
	{ "wheelDeltaY", input_wheel_delta_y, NULL },
	{ "wheelDelta", input_wheel_delta, NULL },
	{ "momentum", input_momentum, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The constants of WheelEvent: the units of the distances.  The table is
 * constant for the life of the program.
 */
static const struct bind_constant wheel_event_constants[] = {
	{ "DOM_DELTA_PIXEL", 0 },
	{ "DOM_DELTA_LINE", 1 },
	{ "DOM_DELTA_PAGE", 2 },
	{ NULL, 0 }
};

/*
 * The WheelEvent interface.
 */
const struct bind_interface bind_wheel_event_interface = {
	"WheelEvent", BIND_MOUSE_EVENT, 1, input_construct_wheel, wheel_event_attributes, NULL, wheel_event_constants
};

/*
 * Tells whether a key's press is the user touching a document for the history: Escape, a modifier alone, a key with
 * Alt or Meta and the keys of Back and Forward are not.
 */
int
bind_key_touches_history(
	const char *key,
	unsigned modifiers)
{
	/* The keys no user's touch of a document is taken from. */
	static const char *const untouching[] = {
		"Escape", "Shift", "Control", "Alt", "Meta", "AltGraph", "BrowserBack", "BrowserForward", NULL
	};
	size_t index;
	int differs;

	/* A shortcut (those of Back and Forward among them) is not one either. */
	if ((modifiers & (BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;

	/* Each name that does not count. */
	for (index = 0; untouching[index] != NULL; index++) {
		differs = strcmp(key, untouching[index]);
		if (differs == 0)
			return 0;
	}

	/* Succeeded: the press touches the document. */
	return 1;
}

/*
 * Fires a trusted key event (keydown, keyup or keypress; it bubbles, is composed and
 * can be canceled) at a node.
 */
int
bind_fire_key_event(
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	const struct bind_key *key,
	int *canceled)
{
	return bind_fire_key_event_covered(VM_COVER_NONE, window, target, type, key, canceled);
}

int
bind_fire_key_event_covered(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	const struct bind_key *key,
	int *canceled)
{
	struct vm_heap *heap;
	struct bind_event *event;
	struct vm_string *name;
	vm_value event_value;
	vm_value target_value;
	vm_value kept_realm;
	int differs;
	size_t mark;
	int touches;
	int status;

	/*
	 * A key's press is the user's activation, the one that leaves fullscreen or a dialog aside; a modifier alone or a
	 * shortcut is no touch of the document for the history.
	 */
	if (strcmp(type, "keydown") == 0 && strcmp(key->key, "Escape") != 0) {
		touches = bind_key_touches_history(key->key, key->modifiers);
		if (touches)
			bind_window_activate(window);
		else
			bind_window_activate_untouched(window);
	}

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &event_value);
	vm_pin_local(heap, &target_value);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The event and its target. */
	*canceled = 0;
	status = bind_event_prepare(
		window,
		target,
		BIND_KEYBOARD_EVENT,
		type,
		BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED,
		&event_value,
		&target_value,
		&event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The key's value. */
	name = vm_string_from_utf8(heap, key->key, strlen(key->key));
	if (name == NULL)
		return vm_pin_return(heap, mark, ENOMEM);
	event->key = name;
	vm_heap_barrier(heap, &event->cell, name);

	/* The key's code. */
	name = vm_string_from_utf8(heap, key->code, strlen(key->code));
	if (name == NULL)
		return vm_pin_return(heap, mark, ENOMEM);
	event->code = name;
	vm_heap_barrier(heap, &event->cell, name);

	/* The legacy number of the key's code. */
	event->key_code = (uint32_t)input_string_code(event->code);

	/* Which of the keys of one meaning it is. */
	event->location = input_code_location(key->code);

	/* The key an input method takes is "Process", which has no code and is told as 229, as browsers tell it. */
	differs = strcmp(key->key, "Process");
	if (differs == 0)
		event->key_code = 229U;

	/* A keypress tells the character it types instead: the first UTF-16 unit of its key, or Enter's carriage return, as charCode and keyCode. */
	if (strcmp(type, "keypress") == 0) {
		event->char_code = 0U;
		if (strcmp(key->key, "Enter") == 0)
			event->char_code = 13U;
		else if (event->key->length > 0U)
			event->char_code = vm_string_at(event->key, 0);
		event->key_code = event->char_code;
	}

	/* Whether it repeats, and the modifiers held. */
	event->repeat = key->repeat;
	event->composing = key->composing;
	event->mouse.modifiers = key->modifiers;

	/* The dispatch. */
	status = bind_dispatch_covered(cover, window, target_value, event_value, canceled);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the event is dispatched. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * Fires a trusted wheel event (it bubbles and is composed, and can be canceled when cancelable) at a node,
 * with the pointer's place and the distances.
 */
int
bind_fire_wheel_event(
	struct bind_window *window,
	struct dom_node *target,
	const struct bind_mouse *mouse,
	int cancelable,
	int *canceled)
{
	return bind_fire_wheel_event_covered(VM_COVER_NONE, window, target, mouse, cancelable, canceled);
}

int
bind_fire_wheel_event_covered(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_node *target,
	const struct bind_mouse *mouse,
	int cancelable,
	int *canceled)
{
	struct vm_heap *heap;
	struct bind_event *event;
	vm_value event_value;
	vm_value target_value;
	vm_value kept_realm;
	unsigned flags;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &event_value);
	vm_pin_local(heap, &target_value);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The event and its target. */
	*canceled = 0;
	flags = BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED;
	if (cancelable)
		flags |= BIND_EVENT_CANCELABLE;
	status = bind_event_prepare(
		window,
		target,
		BIND_WHEEL_EVENT,
		"wheel",
		flags,
		&event_value,
		&target_value,
		&event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The pointer and the distances, and the legacy ones: 120 to a notch of 100 pixels, the other way. */
	bind_event_set_mouse(window, event, mouse);
	event->wheel_delta_x = input_wheel_from_delta(-event->mouse.delta_x * 120.0 / 100.0);
	event->wheel_delta_y = input_wheel_from_delta(-event->mouse.delta_y * 120.0 / 100.0);

	/* The dispatch. */
	status = bind_dispatch_covered(cover, window, target_value, event_value, canceled);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the event is dispatched. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * Fires a trusted focus event at a node: focus and blur, which do not
 * bubble, or focusin and focusout, which do, with the other element of the
 * change as relatedTarget (NULL for none).  None can be canceled; all are composed.
 */
int
bind_fire_focus_event(
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	int bubbles,
	struct dom_node *related)
{
	struct bind_event *event;
	vm_value event_value;
	vm_value target_value;
	vm_value related_value;
	unsigned flags;
	int canceled;
	size_t mark;
	int status;

	/* Whether it bubbles. */
	flags = BIND_EVENT_COMPOSED;
	if (bubbles)
		flags |= BIND_EVENT_BUBBLES;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(target->document->heap);
	vm_pin_local(target->document->heap, &event_value);
	vm_pin_local(target->document->heap, &related_value);
	vm_pin_local(target->document->heap, &target_value);

	/* The other element of the change (relatedTarget), when there is one. */
	related_value = VM_VALUE_NULL;
	if (related != NULL) {
		status = bind_wrap(window, related, &related_value);
		if (status != 0)
			return vm_pin_return(target->document->heap, mark, status);
	}

	/* The event and its target. */
	status = bind_event_prepare(window, target, BIND_FOCUS_EVENT, type, flags, &event_value, &target_value, &event);
	if (status != 0)
		return vm_pin_return(target->document->heap, mark, status);
	event->related = related_value;
	vm_heap_barrier_value(window->realm->heap, &event->cell, related_value);

	/* The dispatch; nothing can cancel it. */
	status = bind_dispatch(window, target_value, event_value, &canceled);
	if (status != 0)
		return vm_pin_return(target->document->heap, mark, status);

	/* Succeeded: the event is dispatched. */
	return vm_pin_return(target->document->heap, mark, 0);
}

/* Reports whether Shift was held on a MouseEvent (shiftKey). */
int
bind_event_shift_key(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The modifier's flag. */
	status = input_modifier(realm, this_value, BIND_MOUSE_EVENT, BIND_MOD_SHIFT, result);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	return 0;
}

/* Reports whether Control was held on a MouseEvent (ctrlKey). */
int
bind_event_ctrl_key(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The modifier's flag. */
	status = input_modifier(realm, this_value, BIND_MOUSE_EVENT, BIND_MOD_CTRL, result);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	return 0;
}

/* Reports whether Alt was held on a MouseEvent (altKey). */
int
bind_event_alt_key(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The modifier's flag. */
	status = input_modifier(realm, this_value, BIND_MOUSE_EVENT, BIND_MOD_ALT, result);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	return 0;
}

/* Reports whether Meta was held on a MouseEvent (metaKey). */
int
bind_event_meta_key(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The modifier's flag. */
	status = input_modifier(realm, this_value, BIND_MOUSE_EVENT, BIND_MOD_META, result);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	return 0;
}

/* Reports whether Shift was held on a KeyboardEvent (shiftKey). */
static int
input_key_shift_key(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The modifier's flag. */
	status = input_modifier(realm, this_value, BIND_KEYBOARD_EVENT, BIND_MOD_SHIFT, result);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	return 0;
}

/* Reports whether Control was held on a KeyboardEvent (ctrlKey). */
static int
input_key_ctrl_key(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The modifier's flag. */
	status = input_modifier(realm, this_value, BIND_KEYBOARD_EVENT, BIND_MOD_CTRL, result);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	return 0;
}

/* Reports whether Alt was held on a KeyboardEvent (altKey). */
static int
input_key_alt_key(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The modifier's flag. */
	status = input_modifier(realm, this_value, BIND_KEYBOARD_EVENT, BIND_MOD_ALT, result);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	return 0;
}

/* Reports whether Meta was held on a KeyboardEvent (metaKey). */
static int
input_key_meta_key(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The modifier's flag. */
	status = input_modifier(realm, this_value, BIND_KEYBOARD_EVENT, BIND_MOD_META, result);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	return 0;
}

/*
 * Takes the modifiers of an event's init (EventModifierInit's members, in
 * the dictionary's order: altKey, ctrlKey, metaKey, modifierAltGraph,
 * modifierCapsLock, modifierFn, modifierNumLock, modifierScrollLock,
 * modifierSymbol and shiftKey) into an event made by a constructor.
 */
int
bind_event_init_modifiers(
	struct vm_realm *realm,
	vm_value init,
	struct bind_event *event)
{
	static const char *const names[10] = {
		"altKey", "ctrlKey", "metaKey", "modifierAltGraph", "modifierCapsLock",
		"modifierFn", "modifierNumLock", "modifierScrollLock", "modifierSymbol", "shiftKey"
	};
	static const unsigned flags[10] = {
		BIND_MOD_ALT, BIND_MOD_CTRL, BIND_MOD_META, BIND_MOD_ALTGRAPH, BIND_MOD_CAPSLOCK,
		BIND_MOD_FN, BIND_MOD_NUMLOCK, BIND_MOD_SCROLLLOCK, BIND_MOD_SYMBOL, BIND_MOD_SHIFT
	};
	vm_value value;
	int present;
	int held;
	int index;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &init);
	vm_pin_local(realm->heap, &value);

	/* Each modifier the init says was held. */
	for (index = 0; index < 10; index++) {
		status = bind_get_option(realm, init, names[index], &present, &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* A true value sets the modifier's flag. */
		held = vm_to_boolean(value);
		if (present && held)
			event->mouse.modifiers |= flags[index];
	}

	/* Succeeded: the modifiers are taken. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports the key's value (key). */
static int
input_key_key(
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
	status = input_event_this(realm, this_value, BIND_KEYBOARD_EVENT, &event);
	if (status != 0)
		return status;

	/* An event without a key reports the empty string. */
	if (event->key == NULL) {
		status = bind_string(realm, "", result);
		return status;
	}

	/* Succeeded: the key is reported. */
	*result = vm_value_cell(event->key);
	return 0;
}

/* Reports the key's physical code (code). */
static int
input_key_code(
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
	status = input_event_this(realm, this_value, BIND_KEYBOARD_EVENT, &event);
	if (status != 0)
		return status;

	/* An event without a code reports the empty string. */
	if (event->code == NULL) {
		status = bind_string(realm, "", result);
		return status;
	}

	/* Succeeded: the code is reported. */
	*result = vm_value_cell(event->code);
	return 0;
}

/* Reports whether the key is held and repeating (repeat). */
static int
input_key_repeat(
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
	status = input_event_this(realm, this_value, BIND_KEYBOARD_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	*result = vm_value_boolean(event->repeat);
	return 0;
}

/* Reports where the key is on the keyboard (location). */
static int
input_key_location(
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
	status = input_event_this(realm, this_value, BIND_KEYBOARD_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the location is reported. */
	*result = vm_value_number((double)event->location);
	return 0;
}

/* Reports whether the key is part of a composition (isComposing). */
static int
input_key_composing(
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
	status = input_event_this(realm, this_value, BIND_KEYBOARD_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	*result = vm_value_boolean(event->composing);
	return 0;
}

/* Reports the key's legacy number (keyCode). */
static int
input_key_number(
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
	status = input_event_this(realm, this_value, BIND_KEYBOARD_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the number is reported. */
	*result = vm_value_number((double)event->key_code);
	return 0;
}

/* Reports the legacy number of the character a key typed (charCode). */
static int
input_key_char(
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
	status = input_event_this(realm, this_value, BIND_KEYBOARD_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the number is reported. */
	*result = vm_value_number((double)event->char_code);
	return 0;
}

/* Reports the wheel's horizontal distance in pixels (deltaX). */
static int
input_delta_x(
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
	status = input_event_this(realm, this_value, BIND_WHEEL_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the distance is reported. */
	*result = vm_value_number(event->mouse.delta_x);
	return 0;
}

/* Reports the wheel's vertical distance in pixels (deltaY; positive is down). */
static int
input_delta_y(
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
	status = input_event_this(realm, this_value, BIND_WHEEL_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the distance is reported. */
	*result = vm_value_number(event->mouse.delta_y);
	return 0;
}

/* Reports the wheel's depth (deltaZ). */
static int
input_delta_z(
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
	status = input_event_this(realm, this_value, BIND_WHEEL_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the depth is reported. */
	*result = vm_value_number(event->delta_z);
	return 0;
}

/* Reports the unit of the wheel's distances (deltaMode: 0 pixels, 1 lines, 2 pages). */
static int
input_delta_mode(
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
	status = input_event_this(realm, this_value, BIND_WHEEL_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the unit is reported. */
	*result = vm_value_number((double)event->delta_mode);
	return 0;
}

/* Reports the wheel's legacy horizontal distance (wheelDeltaX). */
static int
input_wheel_delta_x(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The distance. */
	status = input_wheel_legacy(realm, this_value, 0, result);
	return status;
}

/* Reports the wheel's legacy vertical distance (wheelDeltaY). */
static int
input_wheel_delta_y(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The distance. */
	status = input_wheel_legacy(realm, this_value, 1, result);
	return status;
}

/* Reports the wheel's legacy distance (wheelDelta: the vertical one, or the horizontal one when that is 0). */
static int
input_wheel_delta(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The distance. */
	status = input_wheel_legacy(realm, this_value, 2, result);
	return status;
}

/* Reports whether the turn is a fling's (momentum). */
static int
input_momentum(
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
	status = input_event_this(realm, this_value, BIND_WHEEL_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: whether it is a fling's is reported. */
	*result = vm_value_boolean(event->momentum);
	return 0;
}

/* Reports one of the wheel's legacy distances (which: 0 wheelDeltaX, 1 wheelDeltaY, 2 wheelDelta). */
static int
input_wheel_legacy(
	struct vm_realm *realm,
	vm_value this_value,
	int which,
	vm_value *result)
{
	struct bind_event *event;
	int32_t number;
	int status;

	/* The event. */
	status = input_event_this(realm, this_value, BIND_WHEEL_EVENT, &event);
	if (status != 0)
		return status;

	/* The horizontal distance, or the vertical one (wheelDelta's, unless it is 0). */
	number = event->wheel_delta_x;
	if (which == 1)
		number = event->wheel_delta_y;
	else if (which == 2 && event->wheel_delta_y != 0)
		number = event->wheel_delta_y;

	/* Succeeded: the distance is reported. */
	*result = vm_value_number((double)number);
	return 0;
}

/* Takes a distance into a legacy one: the whole part, held to a long's range. */
static int32_t
input_wheel_from_delta(
	double delta)
{
	/* Beyond the range, its end. */
	if (delta >= 2147483647.0)
		return INT32_MAX;
	if (delta <= -2147483648.0)
		return INT32_MIN;

	/* The whole part (toward 0). */
	return (int32_t)delta;
}

/* Takes a legacy distance into a distance: the other way, held to a long's range. */
static double
input_delta_from_wheel(
	int32_t wheel)
{
	/* The least long has no long the other way. */
	if (wheel == INT32_MIN)
		return 2147483647.0;

	/* The other way. */
	return (double)-wheel;
}

/* Reports the other target of a focus change (relatedTarget), or null. */
static int
input_related_target(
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
	status = input_event_this(realm, this_value, BIND_FOCUS_EVENT, &event);
	if (status != 0)
		return status;

	/* Succeeded: the other target, or null. */
	*result = event->related;
	return 0;
}

/*
 * Makes a KeyboardEvent (new KeyboardEvent(type, init)) with the init's
 * members, taken in the order of the dictionaries: the modifiers, then
 * charCode, code, isComposing, key, keyCode, location and repeat.
 */
static int
input_construct_keyboard(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_cell *event_root;
	vm_value init;
	vm_value value;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event with its type and init. */
	status = bind_event_construct(realm, BIND_KEYBOARD_EVENT, args, count, result, &event);
	if (status != 0)
		return status;
	event_root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &init);
	vm_pin_local(realm->heap, &value);

	/* The modifiers. */
	init = js_argument(args, count, 1);
	status = bind_event_init_modifiers(realm, init, event);
	if (status != 0)
		goto cleanup;

	/* The legacy number of the character. */
	status = input_init_unsigned(realm, init, "charCode", &event->char_code);
	if (status != 0)
		goto cleanup;

	/* The code. */
	status = input_init_string(realm, init, "code", &event->code);
	if (status != 0)
		goto cleanup;
	vm_heap_barrier(realm->heap, &event->cell, event->code);

	/* Whether it is part of a composition. */
	status = bind_get_option(realm, init, "isComposing", &present, &value);
	if (status != 0)
		goto cleanup;
	event->composing = vm_to_boolean(value);

	/* The key. */
	status = input_init_string(realm, init, "key", &event->key);
	if (status != 0)
		goto cleanup;
	vm_heap_barrier(realm->heap, &event->cell, event->key);

	/* The legacy number of the key. */
	status = input_init_unsigned(realm, init, "keyCode", &event->key_code);
	if (status != 0)
		goto cleanup;

	/* Where the key is on the keyboard. */
	status = input_init_unsigned(realm, init, "location", &event->location);
	if (status != 0)
		goto cleanup;

	/* Whether it repeats. */
	status = bind_get_option(realm, init, "repeat", &present, &value);
	if (status != 0)
		goto cleanup;
	event->repeat = vm_to_boolean(value);

	/* The initialized event now belongs to the constructor's caller. */
cleanup:
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* Makes a WheelEvent (new WheelEvent(type, init)) with the init's pointer and distances. */
static int
input_construct_wheel(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_cell *event_root;
	vm_value init;
	vm_value value;
	int32_t wheel_x;
	int32_t wheel_y;
	int present;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event with its type and init. */
	status = bind_event_construct(realm, BIND_WHEEL_EVENT, args, count, result, &event);
	if (status != 0)
		return status;
	event_root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &init);
	vm_pin_local(realm->heap, &value);

	/* The pointer's part of the init. */
	init = js_argument(args, count, 1);
	status = bind_event_init_mouse(realm, init, event);
	if (status != 0)
		goto cleanup;

	/* The unit of the distances, then the distances (the dictionary's order). */
	status = input_init_unsigned(realm, init, "deltaMode", &event->delta_mode);
	if (status != 0)
		goto cleanup;
	status = input_init_finite(realm, init, "deltaX", &event->mouse.delta_x);
	if (status != 0)
		goto cleanup;
	status = input_init_finite(realm, init, "deltaY", &event->mouse.delta_y);
	if (status != 0)
		goto cleanup;
	status = input_init_finite(realm, init, "deltaZ", &event->delta_z);
	if (status != 0)
		goto cleanup;

	/* Whether it is a fling's, then the legacy distances. */
	status = bind_get_option(realm, init, "momentum", &present, &value);
	if (status != 0)
		goto cleanup;
	event->momentum = vm_to_boolean(value);
	wheel_x = 0;
	status = input_init_long(realm, init, "wheelDeltaX", &wheel_x);
	if (status != 0)
		goto cleanup;
	wheel_y = 0;
	status = input_init_long(realm, init, "wheelDeltaY", &wheel_y);
	if (status != 0)
		goto cleanup;

	/* A legacy distance not given (0) is the distance's whole part. */
	event->wheel_delta_x = wheel_x;
	if (wheel_x == 0)
		event->wheel_delta_x = input_wheel_from_delta(event->mouse.delta_x);
	event->wheel_delta_y = wheel_y;
	if (wheel_y == 0)
		event->wheel_delta_y = input_wheel_from_delta(event->mouse.delta_y);

	/* A distance not given (0) is the given legacy one the other way. */
	if (event->mouse.delta_x == 0.0)
		event->mouse.delta_x = input_delta_from_wheel(wheel_x);
	if (event->mouse.delta_y == 0.0)
		event->mouse.delta_y = input_delta_from_wheel(wheel_y);

	/* The initialized event now belongs to the constructor's caller. */
cleanup:
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* Makes a FocusEvent (new FocusEvent(type, init)). */
static int
input_construct_focus(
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
	status = bind_event_construct(realm, BIND_FOCUS_EVENT, args, count, result, &event);
	if (status != 0)
		return status;

	/* The other target of the change. */
	status = bind_event_init_related(realm, js_argument(args, count, 1), event);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/*
 * Finds the event state a getter's this value stands for when the event is
 * of an interface or derives from it, throwing a TypeError otherwise.
 */
static int
input_event_this(
	struct vm_realm *realm,
	vm_value this_value,
	int interface,
	struct bind_event **event)
{
	int status;

	/* The state, or the error of a getter on the wrong object. */
	status = bind_event_this(realm, this_value, interface, event);
	if (status != 0)
		return status;

	/* Succeeded: the event is found. */
	return 0;
}

/* Reports whether an event says a modifier was held. */
static int
input_modifier(
	struct vm_realm *realm,
	vm_value this_value,
	int interface,
	unsigned modifier,
	vm_value *result)
{
	struct bind_event *event;
	int status;

	/* The event. */
	status = input_event_this(realm, this_value, interface, &event);
	if (status != 0)
		return status;

	/* A held modifier is true. */
	*result = VM_VALUE_FALSE;
	if ((event->mouse.modifiers & modifier) != 0U)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the flag is reported. */
	return 0;
}

/*
 * Reports whether an event says the modifier a name stands for was held
 * (getModifierState): the receiver must be a MouseEvent, or a KeyboardEvent
 * for the keyboard's own method.
 */
static int
input_modifier_state(
	struct vm_realm *realm,
	vm_value this_value,
	int keyboard,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_string *name;
	int genuine;
	int status;
	int index;

	/* The receiver must be a genuine event of the interface the method belongs to. */
	*result = VM_VALUE_FALSE;
	event = bind_event_of(this_value);
	genuine = 0;
	if (event != NULL) {
		if (keyboard)
			genuine = event->interface == BIND_KEYBOARD_EVENT;
		else
			genuine = bind_event_is_mouse(event->interface);
	}
	if (!genuine) {
		status = bind_throw_illegal(realm);
		if (status != 0)
			return status;

		/* A host without a published exception still cannot accept a false brand. */
		return EINVAL;
	}

	/* The name is required. */
	if (count < 1U) {
		if (keyboard)
			status = vm_throw_type_error(realm, "Failed to execute 'getModifierState' on 'KeyboardEvent': 1 argument required, but only 0 present.");
		else
			status = vm_throw_type_error(realm, "Failed to execute 'getModifierState' on 'MouseEvent': 1 argument required, but only 0 present.");
		return status;
	}

	/* The name as a string. */
	status = bind_to_string(realm, args[0], &name);
	if (status != 0)
		return status;

	/* A known name whose flag the event holds is true; any other is false. */
	for (index = 0; input_modifier_names[index].name != NULL; index++) {
		if (!vm_string_equal_ascii(name, input_modifier_names[index].name))
			continue;
		if ((event->mouse.modifiers & input_modifier_names[index].flag) != 0U)
			*result = VM_VALUE_TRUE;
		break;
	}

	/* Succeeded: the state is reported. */
	return 0;
}

/* Reports whether a MouseEvent says a modifier was held (getModifierState). */
int
bind_mouse_get_modifier_state(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The state. */
	status = input_modifier_state(realm, this_value, 0, args, count, result);
	return status;
}

/* Reports whether a KeyboardEvent says a modifier was held (getModifierState). */
static int
input_get_modifier_state(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The state. */
	status = input_modifier_state(realm, this_value, 1, args, count, result);
	return status;
}

/* Takes a string member of an event's init, when it is there (it stays as it was otherwise). */
static int
input_init_string(
	struct vm_realm *realm,
	vm_value init,
	const char *name,
	struct vm_string **string)
{
	vm_value value;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The member. */
	status = bind_get_option(realm, init, name, &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present)
		return vm_pin_return(realm->heap, mark, 0);

	/* Its string. */
	status = bind_to_string(realm, value, string);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the string is taken. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Takes a finite number member of an event's init, when it is there (it
 * stays as it was otherwise): a NaN or an infinity is a TypeError.
 */
static int
input_init_finite(
	struct vm_realm *realm,
	vm_value init,
	const char *name,
	double *number)
{
	vm_value value;
	double taken;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The member. */
	status = bind_get_option(realm, init, name, &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present)
		return vm_pin_return(realm->heap, mark, 0);

	/* Its number, which must be finite. */
	status = vm_to_number(realm, value, &taken);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!isfinite(taken)) {
		status = vm_throw_type_error(realm, "Failed to construct 'WheelEvent': The provided double value is non-finite.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the number is taken. */
	*number = taken;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Takes an unsigned long member of an event's init, when it is there (it stays as it was otherwise). */
static int
input_init_unsigned(
	struct vm_realm *realm,
	vm_value init,
	const char *name,
	uint32_t *number)
{
	vm_value value;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The member. */
	status = bind_get_option(realm, init, name, &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present)
		return vm_pin_return(realm->heap, mark, 0);

	/* Its number. */
	status = vm_to_uint32(realm, value, number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the number is taken. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Takes a long member of an event's init, when it is there (it stays as it was otherwise). */
static int
input_init_long(
	struct vm_realm *realm,
	vm_value init,
	const char *name,
	int32_t *number)
{
	vm_value value;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The member. */
	status = bind_get_option(realm, init, name, &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present)
		return vm_pin_return(realm->heap, mark, 0);

	/* Its number. */
	status = vm_to_int32(realm, value, number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the number is taken. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Finds the legacy number of a key's code: KeyA to KeyZ are the capitals'
 * characters, Digit0 to Digit9 the digits', the named keys the table's,
 * and any other code 0.
 */
static int
input_string_code(
	const struct vm_string *code)
{
	const unsigned char *latin1;
	size_t index;
	int differs;
	int same;

	/* Codes of letters and digits are plain ASCII; a code of wider characters is none of them. */
	if ((code->flags & VM_STRING_WIDE) != 0U)
		return 0;
	latin1 = vm_string_latin1(code);

	/* KeyA to KeyZ: the capital letter. */
	if (code->length == 4U) {
		differs = memcmp(latin1, "Key", 3);
		if (differs == 0 &&
		    latin1[3] >= 'A' &&
		    latin1[3] <= 'Z')
			return (int)latin1[3];
	}

	/* Digit0 to Digit9: the digit. */
	if (code->length == 6U) {
		differs = memcmp(latin1, "Digit", 5);
		if (differs == 0 &&
		    latin1[5] >= '0' &&
		    latin1[5] <= '9')
			return (int)latin1[5];
	}

	/* The named keys, by the table. */
	for (index = 0; input_key_numbers[index].code != NULL; index++) {
		same = vm_string_equal_ascii(code, input_key_numbers[index].code);
		if (same)
			return input_key_numbers[index].number;
	}

	/* Any other key has none. */
	return 0;
}

/*
 * Tells where a key is on the keyboard (KeyboardEvent.location) by its physical code: the left (1) or the right (2) one
 * of a pair of modifiers, a key of the numeric keypad (3), and 0 for any other.
 */
static uint32_t
input_code_location(
	const char *code)
{
	static const char *const pairs[] = { "Shift", "Control", "Alt", "Meta", NULL };
	size_t length;
	size_t index;

	/* The keypad's keys (NumLock's code does not begin so, and is told as no part of it). */
	if (strncmp(code, "Numpad", 6U) == 0)
		return 3U;

	/* The two keys of each modifier. */
	for (index = 0; pairs[index] != NULL; index++) {
		length = strlen(pairs[index]);
		if (strncmp(code, pairs[index], length) != 0)
			continue;
		if (strcmp(code + length, "Left") == 0)
			return 1U;
		if (strcmp(code + length, "Right") == 0)
			return 2U;
	}

	/* The key is the only one of its meaning. */
	return 0U;
}
