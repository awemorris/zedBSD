/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PointerEvent: a MouseEvent that also says which pointer it comes from
 * (the mouse, a finger or a pen), how large its contact is and how hard it
 * presses, and the function the browser fires it with.
 *
 * Only the mouse, the touch and the pen are named; a pen's tilt and twist
 * and the tangential pressure are not measured, so they report their
 * resting values (the pen upright, no twist).
 */

#include "bind/internal.h"

#include <errno.h>
#include <string.h>

/* The altitude of a pointer that is upright (pi over two radians). */
#define POINTER_ALTITUDE_UPRIGHT 1.5707963267948966

static int pointer_this(struct vm_realm *realm, vm_value this_value, struct bind_event **event);
static int pointer_id(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_width(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_height(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_pressure(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_zero(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_altitude(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_type(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_primary(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_coalesced(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_predicted(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_init_number(struct vm_realm *realm, vm_value init, const char *name, double *number);

/*
 * The attributes of PointerEvent.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute pointer_event_attributes[] = {
	{ "pointerId", pointer_id, NULL },
	{ "width", pointer_width, NULL },
	{ "height", pointer_height, NULL },
	{ "pressure", pointer_pressure, NULL },
	{ "tangentialPressure", pointer_zero, NULL },
	{ "tiltX", pointer_zero, NULL },
	{ "tiltY", pointer_zero, NULL },
	{ "twist", pointer_zero, NULL },
	{ "altitudeAngle", pointer_altitude, NULL },
	{ "azimuthAngle", pointer_zero, NULL },
	{ "pointerType", pointer_type, NULL },
	{ "isPrimary", pointer_primary, NULL },
	{ NULL, NULL, NULL }
};

/* The operations of PointerEvent: the movements it stands for. */
static const struct bind_operation pointer_event_operations[] = {
	{ "getCoalescedEvents", 0, pointer_coalesced },
	{ "getPredictedEvents", 0, pointer_predicted },
	{ NULL, 0, NULL }
};

/*
 * The PointerEvent interface.
 */
const struct bind_interface bind_pointer_event_interface = {
	"PointerEvent", BIND_MOUSE_EVENT, 1, pointer_construct, pointer_event_attributes, pointer_event_operations, NULL
};

/*
 * Fires a trusted pointer event at a node with the flags asked for
 * (bubbles, cancelable, composed), the place and button of the pointer,
 * the pointer itself and the other target of a crossing (NULL for none).
 */
int
bind_fire_pointer_event(
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	unsigned flags,
	const struct bind_mouse *mouse,
	const struct bind_pointer *pointer,
	struct dom_node *related,
	int *canceled)
{
	struct bind_event *event;
	vm_value related_value;
	vm_value event_value;
	vm_value target_value;
	int status;

	/* The other target's object, when there is one. */
	*canceled = 0;
	related_value = VM_VALUE_NULL;
	if (related != NULL) {
		status = bind_wrap(window, related, &related_value);
		if (status != 0)
			return status;
	}

	/* A mouse's press, or a touch's or a pen's lift, is the user's activation. */
	if (pointer != NULL &&
	    ((strcmp(type, "pointerdown") == 0 && pointer->type == BIND_POINTER_MOUSE) || (strcmp(type, "pointerup") == 0 && pointer->type != BIND_POINTER_MOUSE)))
		bind_window_activate(window);

	/* The event and its target. */
	status = bind_event_prepare(window, target, BIND_POINTER_EVENT, type, flags, &event_value, &target_value, &event);
	if (status != 0)
		return status;

	/* The place, the count of the clicks, the pointer and the other target. */
	bind_event_set_mouse(event, mouse);
	event->detail = vm_value_int32(mouse->detail);
	event->related = related_value;
	vm_heap_barrier_value(window->realm->heap, &event->cell, related_value);
	bind_event_set_pointer(event, pointer);

	/* The dispatch. */
	status = bind_dispatch(window, target_value, event_value, canceled);
	if (status != 0)
		return status;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/*
 * Gives a pointer event the pointer it comes from; NULL is none (a click of the keyboard or of a script): the number
 * -1, no kind, not primary, a contact of 1 by 1 and no pressure.
 */
void
bind_event_set_pointer(
	struct bind_event *event,
	const struct bind_pointer *pointer)
{
	/* No pointing device. */
	if (pointer == NULL) {
		event->pointer_id = -1;
		event->pointer_type = BIND_POINTER_NONE;
		event->is_primary = 0;
		event->pointer_width = 1.0;
		event->pointer_height = 1.0;
		event->pressure = 0.0;
		return;
	}

	/* The pointer as given. */
	event->pointer_id = pointer->id;
	event->pointer_type = pointer->type;
	event->is_primary = pointer->primary;
	event->pointer_width = pointer->width;
	event->pointer_height = pointer->height;
	event->pressure = pointer->pressure;
}

/* Finds the pointer event a getter's this value stands for, throwing a TypeError otherwise. */
static int
pointer_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct bind_event **event)
{
	int status;

	/* The state, which must be a PointerEvent's. */
	*event = bind_event_of(this_value);
	if (*event == NULL || (*event)->interface != BIND_POINTER_EVENT) {
		status = bind_throw_illegal(realm);
		if (status != 0)
			return status;

		/* A host without a published exception still cannot accept a false brand. */
		return EINVAL;
	}

	/* Succeeded: the event is found. */
	return 0;
}

/* Reports the pointer's number (pointerId). */
static int
pointer_id(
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
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the number is reported. */
	*result = vm_value_int32(event->pointer_id);
	return 0;
}

/* Reports the width of the pointer's contact in CSS pixels (width). */
static int
pointer_width(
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
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the width is reported. */
	*result = vm_value_number(event->pointer_width);
	return 0;
}

/* Reports the height of the pointer's contact in CSS pixels (height). */
static int
pointer_height(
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
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the height is reported. */
	*result = vm_value_number(event->pointer_height);
	return 0;
}

/* Reports how hard the pointer presses, from 0 to 1 (pressure). */
static int
pointer_pressure(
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
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the pressure is reported. */
	*result = vm_value_number(event->pressure);
	return 0;
}

/* Reports zero: what a pointer that is not measured for it has (tangentialPressure, tiltX, tiltY, twist, azimuthAngle). */
static int
pointer_zero(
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
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: zero. */
	*result = vm_value_int32(0);
	return 0;
}

/* Reports the angle of the pointer above the surface: upright (altitudeAngle). */
static int
pointer_altitude(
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
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: upright. */
	*result = vm_value_number(POINTER_ALTITUDE_UPRIGHT);
	return 0;
}

/* Reports the kind of the pointer: "mouse", "touch", "pen" or the empty string (pointerType). */
static int
pointer_type(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	const char *name;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* The kind's name. */
	name = "";
	if (event->pointer_type == BIND_POINTER_MOUSE)
		name = "mouse";
	else if (event->pointer_type == BIND_POINTER_TOUCH)
		name = "touch";
	else if (event->pointer_type == BIND_POINTER_PEN)
		name = "pen";
	status = bind_string(realm, name, result);
	if (status != 0)
		return status;

	/* Succeeded: the name is reported. */
	return 0;
}

/* Reports whether the pointer is the primary one of its kind (isPrimary). */
static int
pointer_primary(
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
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* Succeeded: the flag is reported. */
	*result = vm_value_boolean(event->is_primary);
	return 0;
}

/*
 * Reports the movements an event stands for (getCoalescedEvents): a
 * pointermove from the browser stands for itself alone, any other event
 * for none.
 */
static int
pointer_coalesced(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_object *array;
	struct vm_cell *array_root;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* The array, which survives the allocation of its element. */
	status = bind_array_create(realm, &array);
	if (status != 0)
		return status;
	array_root = &array->cell;
	status = vm_heap_add_root(realm->heap, &array_root);
	if (status != 0)
		return status;

	/* A trusted pointermove stands for itself. */
	if (event->trusted && vm_string_equal_ascii(event->type, "pointermove")) {
		status = vm_object_define(realm->heap, array, vm_value_int32(0), this_value, VM_PROPERTY_DEFAULT);
		if (status != 0) {
			vm_heap_remove_root(realm->heap, &array_root);
			return status;
		}
	}
	vm_heap_remove_root(realm->heap, &array_root);

	/* Succeeded: the movements are reported. */
	*result = vm_value_cell(array);
	return 0;
}

/* Reports the movements the browser expects (getPredictedEvents): none, as it does not predict. */
static int
pointer_predicted(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_object *array;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The event. */
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* An empty array. */
	status = bind_array_create(realm, &array);
	if (status != 0)
		return status;

	/* Succeeded: none is expected. */
	*result = vm_value_cell(array);
	return 0;
}

/*
 * Makes a PointerEvent (new PointerEvent(type, init)): a MouseEvent's init,
 * then the pointer's number, kind, contact size, pressure and whether it is
 * primary.  Without them the pointer has the number 0, no kind, a contact of
 * 1 by 1 and no pressure.
 */
static int
pointer_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_event *event;
	struct vm_cell *event_root;
	struct vm_string *kind;
	vm_value init;
	vm_value value;
	int present;
	int same;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event with its type and init. */
	status = bind_event_construct(realm, BIND_POINTER_EVENT, args, count, result, &event);
	if (status != 0)
		return status;
	event_root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* What a pointer without an init has. */
	event->pointer_type = BIND_POINTER_NONE;
	event->pointer_width = 1.0;
	event->pointer_height = 1.0;

	/* The mouse's part of the init. */
	init = js_argument(args, count, 1);
	status = bind_event_init_mouse(realm, init, event);
	if (status != 0)
		goto cleanup;

	/* The pointer's number. */
	status = bind_get_option(realm, init, "pointerId", &present, &value);
	if (status != 0)
		goto cleanup;
	if (present) {
		status = vm_to_int32(realm, value, &event->pointer_id);
		if (status != 0)
			goto cleanup;
	}

	/* The size of its contact. */
	status = pointer_init_number(realm, init, "width", &event->pointer_width);
	if (status != 0)
		goto cleanup;
	status = pointer_init_number(realm, init, "height", &event->pointer_height);
	if (status != 0)
		goto cleanup;

	/* Its pressure. */
	status = pointer_init_number(realm, init, "pressure", &event->pressure);
	if (status != 0)
		goto cleanup;

	/* Its kind: a name the engine does not know leaves it as none. */
	status = bind_get_option(realm, init, "pointerType", &present, &value);
	if (status != 0)
		goto cleanup;
	if (present) {
		status = bind_to_string(realm, value, &kind);
		if (status != 0)
			goto cleanup;
		event->pointer_type = BIND_POINTER_NONE;
		same = vm_string_equal_ascii(kind, "mouse");
		if (same)
			event->pointer_type = BIND_POINTER_MOUSE;
		same = vm_string_equal_ascii(kind, "touch");
		if (same)
			event->pointer_type = BIND_POINTER_TOUCH;
		same = vm_string_equal_ascii(kind, "pen");
		if (same)
			event->pointer_type = BIND_POINTER_PEN;
	}

	/* Whether it is the primary pointer. */
	status = bind_get_option(realm, init, "isPrimary", &present, &value);
	if (status != 0)
		goto cleanup;
	event->is_primary = vm_to_boolean(value);

	/* The initialized event now belongs to the constructor's caller. */
cleanup:
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* Takes a number member of a PointerEvent's init, when it is there (it stays as it was otherwise). */
static int
pointer_init_number(
	struct vm_realm *realm,
	vm_value init,
	const char *name,
	double *number)
{
	vm_value value;
	int present;
	int status;

	/* The member. */
	status = bind_get_option(realm, init, name, &present, &value);
	if (status != 0)
		return status;
	if (!present)
		return 0;

	/* Its number. */
	status = vm_to_number(realm, value, number);
	if (status != 0)
		return status;

	/* Succeeded: the number is taken. */
	return 0;
}
