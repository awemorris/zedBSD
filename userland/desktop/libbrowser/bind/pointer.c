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
 * and the tangential pressure are not measured, so the browser's own
 * events report their resting values (the pen upright, no twist), while a
 * constructed event reports what its init gave, the tilt and the angles
 * converted into each other.
 */

#include "bind/internal.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* The altitude of a pointer that is upright (pi over two radians). */
#define POINTER_ALTITUDE_UPRIGHT 1.5707963267948966

/* Pi, which the standard headers need not define. */
#define POINTER_PI 3.14159265358979323846

/* The factors between degrees and radians, multiplied by as the other browsers do. */
#define POINTER_RADIANS_PER_DEGREE (POINTER_PI / 180.0)
#define POINTER_DEGREES_PER_RADIAN (180.0 / POINTER_PI)

static int pointer_this(struct vm_realm *realm, vm_value this_value, struct bind_event **event);
static int pointer_id(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_width(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_height(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_pressure(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_tangential(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_tilt_x(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_tilt_y(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_twist(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_altitude(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_azimuth(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_type(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_primary(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_coalesced(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_predicted(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int pointer_init_double(struct vm_realm *realm, vm_value init, const char *name, int single, int *present, double *number);
static int pointer_init_long(struct vm_realm *realm, vm_value init, const char *name, int *present, int32_t *number);
static double pointer_altitude_of(int32_t tilt_x, int32_t tilt_y);
static double pointer_azimuth_of(int32_t tilt_x, int32_t tilt_y);
static int32_t pointer_tilt_of(double altitude, double azimuth, int vertical);
static int32_t pointer_wrap_tilt(int32_t tilt);
static double pointer_wrap_angle(double angle, double period);

/*
 * The attributes of PointerEvent.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute pointer_event_attributes[] = {
	{ "pointerId", pointer_id, NULL },
	{ "width", pointer_width, NULL },
	{ "height", pointer_height, NULL },
	{ "pressure", pointer_pressure, NULL },
	{ "tangentialPressure", pointer_tangential, NULL },
	{ "tiltX", pointer_tilt_x, NULL },
	{ "tiltY", pointer_tilt_y, NULL },
	{ "twist", pointer_twist, NULL },
	{ "altitudeAngle", pointer_altitude, NULL },
	{ "azimuthAngle", pointer_azimuth, NULL },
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
	return bind_fire_pointer_event_covered(VM_COVER_NONE, window, target, type, flags, mouse, pointer, related, canceled);
}

int
bind_fire_pointer_event_covered(
	struct vm_cover cover,
	struct bind_window *window,
	struct dom_node *target,
	const char *type,
	unsigned flags,
	const struct bind_mouse *mouse,
	const struct bind_pointer *pointer,
	struct dom_node *related,
	int *canceled)
{
	struct vm_heap *heap;
	struct bind_event *event;
	vm_value related_value;
	vm_value event_value;
	vm_value target_value;
	vm_value kept_realm;
	size_t mark;
	int touches;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &event_value);
	vm_pin_local(heap, &related_value);
	vm_pin_local(heap, &target_value);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The other target's object, when there is one. */
	*canceled = 0;
	related_value = VM_VALUE_NULL;
	if (related != NULL) {
		status = bind_wrap(window, related, &related_value);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* A mouse's press, or a touch's or a pen's lift, is the user's activation. */
	if (pointer != NULL &&
	    ((strcmp(type, "pointerdown") == 0 && pointer->type == BIND_POINTER_MOUSE) || (strcmp(type, "pointerup") == 0 && pointer->type != BIND_POINTER_MOUSE))) {
		/* A mouse's Back and Forward buttons do not touch the document (the program steps the history with them). */
		touches = pointer->type != BIND_POINTER_MOUSE || bind_button_touches_history(mouse->button);
		if (touches)
			bind_window_activate(window);
		else
			bind_window_activate_untouched(window);
	}

	/* The event and its target. */
	status = bind_event_prepare(window, target, BIND_POINTER_EVENT, type, flags, &event_value, &target_value, &event);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The place, the count of the clicks, the pointer and the other target. */
	bind_event_set_mouse(window, event, mouse);
	event->detail = vm_value_int32(mouse->detail);
	event->related = related_value;
	vm_heap_barrier_value(heap, &event->cell, related_value);
	bind_event_set_pointer(event, pointer);

	/* The dispatch. */
	status = bind_dispatch_covered(cover, window, target_value, event_value, canceled);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the event is dispatched. */
	return vm_pin_return(heap, mark, 0);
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
		event->altitude = POINTER_ALTITUDE_UPRIGHT;
		return;
	}

	/* The pointer as given. */
	event->pointer_id = pointer->id;
	event->pointer_type = pointer->type;
	event->is_primary = pointer->primary;
	event->pointer_width = pointer->width;
	event->pointer_height = pointer->height;
	event->pressure = pointer->pressure;
	event->altitude = POINTER_ALTITUDE_UPRIGHT;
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

/* Reports the pressure along the pen's surface, from -1 to 1 (tangentialPressure). */
static int
pointer_tangential(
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

	/* Succeeded: the value is reported. */
	*result = vm_value_number(event->tangential_pressure);
	return 0;
}

/* Reports the angle of the pen from the vertical in the plane of the x axis, in degrees (tiltX). */
static int
pointer_tilt_x(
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

	/* Succeeded: the value is reported. */
	*result = vm_value_int32(event->tilt_x);
	return 0;
}

/* Reports the angle of the pen from the vertical in the plane of the y axis, in degrees (tiltY). */
static int
pointer_tilt_y(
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

	/* Succeeded: the value is reported. */
	*result = vm_value_int32(event->tilt_y);
	return 0;
}

/* Reports the pen's rotation around its axis, in degrees (twist). */
static int
pointer_twist(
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

	/* Succeeded: the value is reported. */
	*result = vm_value_int32(event->twist);
	return 0;
}

/* Reports the angle of the pointer above the surface, in radians (altitudeAngle). */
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

	/* Succeeded: the value is reported. */
	*result = vm_value_number(event->altitude);
	return 0;
}

/* Reports the direction the pointer leans in, in radians (azimuthAngle). */
static int
pointer_azimuth(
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

	/* Succeeded: the value is reported. */
	*result = vm_value_number(event->azimuth);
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

	/* The kind a constructor was given, as it was given. */
	if (event->pointer_kind != NULL) {
		*result = vm_value_cell(event->pointer_kind);
		return 0;
	}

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
	vm_value array;
	struct vm_cell *array_root;
	struct vm_object *made;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);
	vm_pin_argument(realm->heap, &this_value);

	/* The event. */
	status = pointer_this(realm, this_value, &event);
	if (status != 0)
		return status;

	/* The array, which survives the allocation of its element. */
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	array = vm_value_cell(made);
	array_root = vm_value_as_cell(array);
	status = vm_heap_add_root(realm->heap, &array_root);
	if (status != 0)
		return status;

	/* A trusted pointermove stands for itself. */
	if (event->trusted && vm_string_equal_ascii(event->type, "pointermove")) {
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(0), this_value, VM_PROPERTY_DEFAULT);
		if (status != 0) {
			vm_heap_remove_root(realm->heap, &array_root);
			return status;
		}
	}
	vm_heap_remove_root(realm->heap, &array_root);

	/* Succeeded: the movements are reported. */
	*result = array;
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
 * then the pointer's angles, contact size, number, kind, pressures, tilt and
 * twist, and whether it is primary, in the order the dictionary lists
 * them.  Without them the pointer has the number 0, no kind, a contact of
 * 1 by 1, no pressure and stands upright.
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
	int has_altitude;
	int has_azimuth;
	int has_tilt_x;
	int has_tilt_y;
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
	event->altitude = POINTER_ALTITUDE_UPRIGHT;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &init);
	vm_pin_local(realm->heap, &value);

	/* The mouse's part of the init. */
	init = js_argument(args, count, 1);
	status = bind_event_init_mouse(realm, init, event);
	if (status != 0)
		goto cleanup;

	/* The members in the dictionary's order: the angles first. */
	status = pointer_init_double(realm, init, "altitudeAngle", 0, &has_altitude, &event->altitude);
	if (status != 0)
		goto cleanup;
	status = pointer_init_double(realm, init, "azimuthAngle", 0, &has_azimuth, &event->azimuth);
	if (status != 0)
		goto cleanup;

	/* The size of its contact. */
	status = pointer_init_double(realm, init, "height", 0, &present, &event->pointer_height);
	if (status != 0)
		goto cleanup;

	/* Whether it is the primary pointer. */
	status = bind_get_option(realm, init, "isPrimary", &present, &value);
	if (status != 0)
		goto cleanup;
	event->is_primary = vm_to_boolean(value);

	/* The pointer's number. */
	status = pointer_init_long(realm, init, "pointerId", &present, &event->pointer_id);
	if (status != 0)
		goto cleanup;

	/* Its kind: kept as given, and a name the engine does not know leaves the kind as none. */
	status = bind_get_option(realm, init, "pointerType", &present, &value);
	if (status != 0)
		goto cleanup;
	if (present) {
		status = bind_to_string(realm, value, &kind);
		if (status != 0)
			goto cleanup;
		event->pointer_kind = kind;
		vm_heap_barrier(realm->heap, &event->cell, kind);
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

	/* Its pressures. */
	status = pointer_init_double(realm, init, "pressure", 1, &present, &event->pressure);
	if (status != 0)
		goto cleanup;
	status = pointer_init_double(realm, init, "tangentialPressure", 1, &present, &event->tangential_pressure);
	if (status != 0)
		goto cleanup;

	/* Its tilt and twist. */
	status = pointer_init_long(realm, init, "tiltX", &has_tilt_x, &event->tilt_x);
	if (status != 0)
		goto cleanup;
	status = pointer_init_long(realm, init, "tiltY", &has_tilt_y, &event->tilt_y);
	if (status != 0)
		goto cleanup;
	status = pointer_init_long(realm, init, "twist", &present, &event->twist);
	if (status != 0)
		goto cleanup;

	/* The width of its contact. */
	status = pointer_init_double(realm, init, "width", 0, &present, &event->pointer_width);
	if (status != 0)
		goto cleanup;

	/* The tilt and the angles describe one lean: when only one pair was given, the other follows it (when both were, neither moves). */
	if ((has_tilt_x || has_tilt_y) && !has_altitude && !has_azimuth) {
		event->altitude = pointer_altitude_of(event->tilt_x, event->tilt_y);
		event->azimuth = pointer_azimuth_of(event->tilt_x, event->tilt_y);
	}
	if ((has_altitude || has_azimuth) && !has_tilt_x && !has_tilt_y) {
		event->tilt_x = pointer_tilt_of(event->altitude, event->azimuth, 0);
		event->tilt_y = pointer_tilt_of(event->altitude, event->azimuth, 1);
	}

	/* The initialized event now belongs to the constructor's caller. */
cleanup:
	vm_heap_remove_root(realm->heap, &event_root);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/*
 * Takes a number member of a PointerEvent's init, when it is there (it
 * stays as it was otherwise): a double, or a float for a single one.  A NaN
 * or an infinity is a TypeError.
 */
static int
pointer_init_double(
	struct vm_realm *realm,
	vm_value init,
	const char *name,
	int single,
	int *present,
	double *number)
{
	vm_value value;
	double taken;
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

	/* Its number, as a float for a single. */
	status = vm_to_number(realm, value, &taken);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (single)
		taken = (double)(float)taken;

	/* Only a finite number is a value. */
	if (!isfinite(taken)) {
		if (single)
			status = vm_throw_type_error(realm, "Failed to construct 'PointerEvent': The provided float value is non-finite.");
		else
			status = vm_throw_type_error(realm, "Failed to construct 'PointerEvent': The provided double value is non-finite.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the number is taken. */
	*number = taken;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Takes a long member of a PointerEvent's init, when it is there (it stays as it was otherwise). */
static int
pointer_init_long(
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

	/* Its number, wrapped into 32 bits. */
	status = vm_to_int32(realm, value, number);
	return vm_pin_return(realm->heap, mark, status);
}

/* Finds the angle above the surface, in radians, a pen with the given tilts (in degrees) makes. */
static double
pointer_altitude_of(
	int32_t tilt_x,
	int32_t tilt_y)
{
	double x;
	double y;

	/* A tilt past a quarter turn is taken as the same line of the pen. */
	tilt_x = pointer_wrap_tilt(tilt_x);
	tilt_y = pointer_wrap_tilt(tilt_y);

	/* Lying flat. */
	if (tilt_x == 90 || tilt_x == -90 || tilt_y == 90 || tilt_y == -90)
		return 0.0;

	/* Tilted in one plane only. */
	x = (double)tilt_x * POINTER_RADIANS_PER_DEGREE;
	y = (double)tilt_y * POINTER_RADIANS_PER_DEGREE;
	if (tilt_x == 0)
		return POINTER_PI / 2.0 - fabs(y);
	if (tilt_y == 0)
		return POINTER_PI / 2.0 - fabs(x);

	/* Succeeded: tilted in both. */
	return atan(1.0 / sqrt(tan(x) * tan(x) + tan(y) * tan(y)));
}

/* Finds the direction, in radians, a pen with the given tilts (in degrees) leans in. */
static double
pointer_azimuth_of(
	int32_t tilt_x,
	int32_t tilt_y)
{
	double azimuth;

	/* A tilt past a quarter turn is taken as the same line of the pen. */
	tilt_x = pointer_wrap_tilt(tilt_x);
	tilt_y = pointer_wrap_tilt(tilt_y);

	/* Tilted in one plane only. */
	if (tilt_x == 0) {
		if (tilt_y > 0)
			return POINTER_PI / 2.0;
		if (tilt_y < 0)
			return 3.0 * POINTER_PI / 2.0;
		return 0.0;
	}
	if (tilt_y == 0) {
		if (tilt_x < 0)
			return POINTER_PI;
		return 0.0;
	}

	/* Lying flat. */
	if (tilt_x == 90 || tilt_x == -90 || tilt_y == 90 || tilt_y == -90)
		return 0.0;

	/* Succeeded: the direction in the full turn. */
	azimuth = atan2(tan((double)tilt_y * POINTER_RADIANS_PER_DEGREE), tan((double)tilt_x * POINTER_RADIANS_PER_DEGREE));
	if (azimuth < 0.0)
		azimuth += 2.0 * POINTER_PI;
	return azimuth;
}

/* Finds the tilt in degrees, along x or along y, of a pen with the given angle above the surface and direction. */
static int32_t
pointer_tilt_of(
	double altitude,
	double azimuth,
	int vertical)
{
	double tilt;
	double half;
	double whole;

	/* Angles outside their ranges are brought in by whole periods first. */
	altitude = pointer_wrap_angle(altitude, POINTER_PI / 2.0);
	azimuth = pointer_wrap_angle(azimuth, 2.0 * POINTER_PI);

	/* A pen above the surface leans by its angle and direction, rounded with halves upward as script rounds them. */
	if (altitude != 0.0) {
		if (vertical)
			tilt = atan(sin(azimuth) / tan(altitude));
		else
			tilt = atan(cos(azimuth) / tan(altitude));
		return (int32_t)floor(tilt * POINTER_DEGREES_PER_RADIAN + 0.5);
	}

	/* A pen in the plane of the surface leans the full way, to the side the direction names. */
	half = POINTER_PI / 2.0;
	whole = 2.0 * POINTER_PI;
	tilt = 0.0;
	if (vertical) {
		if (azimuth == half || (azimuth > 0.0 && azimuth < POINTER_PI))
			tilt = 90.0;
		else if (azimuth == 3.0 * half || (azimuth > POINTER_PI && azimuth < whole))
			tilt = -90.0;
	} else {
		if (azimuth == 0.0 || azimuth == whole || (azimuth > 0.0 && azimuth < half) || (azimuth > 3.0 * half && azimuth < whole))
			tilt = 90.0;
		else if (azimuth == POINTER_PI || (azimuth > half && azimuth < 3.0 * half && azimuth != POINTER_PI && azimuth != 3.0 * half))
			tilt = -90.0;
	}

	/* Succeeded: the tilt. */
	return (int32_t)tilt;
}

/* Brings a tilt in degrees into [-90, 90] by whole half turns. */
static int32_t
pointer_wrap_tilt(
	int32_t tilt)
{
	int64_t degrees;

	/* Wide enough that the steps cannot overflow. */
	degrees = tilt;
	if (degrees > 90)
		degrees -= 180 * ((degrees - 90 + 179) / 180);
	else if (degrees < -90)
		degrees += 180 * ((-90 - degrees + 179) / 180);

	/* Succeeded: the tilt within the range. */
	return (int32_t)degrees;
}

/*
 * Brings an angle into [0, period] by whole periods: one past the period
 * lands in (0, period] and a negative one in [0, period).  Near the range
 * the periods are taken one by one, as the other browsers do, so that the
 * result agrees to the last bit; far from it the remainder is taken at
 * once, so that no value takes long.
 */
static double
pointer_wrap_angle(
	double angle,
	double period)
{
	/* Already within. */
	if (angle >= 0.0 && angle <= period)
		return angle;

	/* Far outside: the remainder first, keeping a positive angle off zero. */
	if (angle > 64.0 * period) {
		angle = fmod(angle, period);
		if (angle == 0.0)
			angle = period;
	} else if (angle < -64.0 * period) {
		angle = fmod(angle, period);
	}

	/* Succeeded: the angle by whole periods. */
	while (angle > period)
		angle -= period;
	while (angle < 0.0)
		angle += period;
	return angle;
}
