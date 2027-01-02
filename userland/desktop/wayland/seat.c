/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The single wl_seat: pointer and keyboard objects, focus and event delivery.
 *
 * Focus follows the display: the surface currently scanned out has the
 * keyboard, and only that surface's client hears it.  The pointer goes to
 * the same window, or to the sub-surface of it under the pointer (p077);
 * while a popup's grab has the pointer, to the surface of the grab's chain
 * under it (p076).  A client that never asks for a pointer or keyboard receives
 * nothing.  wl_touch objects are made here; the fingers are touch.c's.  Coordinates are surface-local integers carried as wl_fixed, the
 * surface being the whole output of --width by --height pixels.
 */

#include "kwl.h"
#include "confirm-ask.h"
#include "menu.h"
#include "titlebar.h"
#include "popup.h"
#include "toplevel.h"
#include "subsurface.h"
#include "data.h"
#include "extras.h"
#include "keymap.h"
#include "ime.h"
#include "record.h"
#include "status-page.h"
#include "typed-character.h"
#include "userland/desktop/typed-log.h"
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* Event opcodes of wl_seat, in protocol order. */
#define SEAT_CAPABILITIES		0U
#define SEAT_NAME			1U

/* Event opcodes of wl_pointer, in protocol order. */
#define POINTER_ENTER			0U
#define POINTER_LEAVE			1U
#define POINTER_MOTION			2U
#define POINTER_BUTTON			3U
#define POINTER_AXIS			4U
#define POINTER_FRAME			5U
#define POINTER_AXIS_SOURCE		6U
#define POINTER_AXIS_STOP		7U
#define POINTER_AXIS_DISCRETE		8U

/* Event opcodes of wl_keyboard, in protocol order. */
#define KEYBOARD_KEYMAP			0U
#define KEYBOARD_ENTER			1U
#define KEYBOARD_LEAVE			2U
#define KEYBOARD_KEY			3U
#define KEYBOARD_MODIFIERS		4U
#define KEYBOARD_REPEAT_INFO		5U

/* The first pointer and seat versions that carry frame/axis_source and release. */
#define POINTER_FRAME_VERSION		5U
#define KEYBOARD_REPEAT_VERSION		4U
#define RELEASE_VERSION			3U
#define SEAT_RELEASE_VERSION		5U

/* Esc (evdev), which gives up a drag and drop. */
#define SEAT_KEY_ESC			1U

/* The L key and the Super modifier's bit (ws035-p102: Super+L locks). */
#define SEAT_KEY_L			38U
#define SEAT_KEY_A			30U
#define SEAT_KEY_S			31U
#define SEAT_KEY_R			19U
#define SEAT_MODIFIER_SUPER		0x40U

/* The modifiers that keep a Super press from being a tap of its own: Shift, Control and Alt. */
#define SEAT_MODIFIER_SHIFT		0x01U
#define SEAT_MODIFIER_CONTROL		0x04U
#define SEAT_MODIFIER_ALT		0x08U
#define SEAT_NAME_VERSION		2U

/* Protocol enumeration values used on the wire. */
#define AXIS_VERTICAL			0U
#define AXIS_HORIZONTAL			1U
#define AXIS_SOURCE_WHEEL		0U
#define AXIS_SOURCE_FINGER		1U
#define KEYMAP_NO_KEYMAP		0U
#define KEYMAP_XKB_V1			1U

/* One wheel notch scrolls this many surface units, as common compositors do. */
#define WHEEL_STEP			15

static int create_device(struct kwl_object *seat, enum kwl_kind kind, const unsigned char *bytes, size_t size);
static void seat_axis(struct kwl_server *server, uint32_t time, int32_t vertical, int32_t horizontal, int32_t vertical_fixed, int32_t horizontal_fixed, uint32_t source);
static void deliver(struct kwl_client *client, uint32_t id, uint32_t opcode, const void *payload, size_t size);
static void pointer_enter(struct kwl_object *pointer, struct kwl_object *surface, uint32_t serial);
static void keyboard_enter(struct kwl_object *keyboard, struct kwl_object *surface, uint32_t serial);
static void keyboard_modifiers(struct kwl_object *keyboard, uint32_t serial);
static void send_leave(struct kwl_object *surface);
static void motion_taken_leave(struct kwl_server *server);
static void set_cursor(struct kwl_server *server, struct kwl_client *client, struct kwl_object *surface, const unsigned char *bytes);
static void send_enter(struct kwl_object *surface);
static void report_seat(struct kwl_client *client);
static int keyboard_keymap(struct kwl_object *keyboard);
static uint32_t pointer_button(struct kwl_object *target, uint32_t time, uint32_t button, uint32_t state, unsigned complete);
static void interactive_clear(struct kwl_server *server);
static void seat_key_pressed(struct kwl_server *server, uint32_t state);
static void seat_super_tapped(struct kwl_server *server, uint32_t key);
static void seat_status_toggle(struct kwl_server *server);

/*
 * Reserves the next nonzero event serial shared by configure and input events.
 */
uint32_t
kwl_next_serial(
	struct kwl_server *server)
{
	/* Zero is never a valid serial, so the wrap skips it. */
	server->serial++;
	if (server->serial == 0)
		server->serial++;

	/* Succeeded: the caller owns this serial for one logical event. */
	return server->serial;
}

/*
 * Sends a newly bound seat its capabilities and, from version 2, its name.
 */
int
kwl_seat_bind(
	struct kwl_object *seat)
{
	unsigned char name[12];
	uint32_t word;
	int error;

	/* The capability bits describe the devices open right now. */
	word = seat->client->server->seat_capabilities;
	error = kwl_emit(seat->client, seat->id, SEAT_CAPABILITIES, &word, sizeof(word));
	if (error != 0)
		return error;

	/* Version 1 seats have no name event. */
	if (seat->version < SEAT_NAME_VERSION)
		return 0;

	/* The name is the string "seat0": a length word, six bytes and two of padding. */
	memset(name, 0, sizeof(name));
	word = 6;
	memcpy(name, &word, sizeof(word));
	memcpy(name + 4, "seat0", 6);
	error = kwl_emit(seat->client, seat->id, SEAT_NAME, name, sizeof(name));
	if (error != 0)
		return error;

	/* Succeeded: the seat knows what it offers. */
	return 0;
}

/*
 * Applies one wl_seat, wl_pointer or wl_keyboard request.
 */
int
kwl_seat_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t surface_id;
	struct kwl_object *surface;
	int error;

	/* Each interface validates its own requests; anything unmatched is refused. */
	error = EPROTO;
	switch (object->kind) {
	case KWL_SEAT:
		/* The seat creates device objects or retires its own binding. */
		if (opcode == 0U) {
			/* get_pointer carries one new_id. */
			error = create_device(object, KWL_POINTER, bytes, size);
		} else if (opcode == 1U) {
			/* get_keyboard carries one new_id. */
			error = create_device(object, KWL_KEYBOARD, bytes, size);
		} else if (opcode == 2U) {
			/* get_touch carries one new_id (the fingers are delivered by touch.c). */
			error = create_device(object, KWL_TOUCH, bytes, size);
		} else if (opcode == 3U && size == 0 && object->version >= SEAT_RELEASE_VERSION) {
			/* release exists from version 5. */
			kwl_object_destroy(object);
			error = 0;
		}

		break;
	case KWL_POINTER:
		/* A pointer names a cursor image or retires its own binding. */
		if (opcode == 0U && size == 16U) {
			/* set_cursor names a surface of the client's own, or none (hides the cursor). */
			memcpy(&surface_id, bytes + 4, sizeof(surface_id));
			error = 0;
			surface = NULL;
			if (surface_id != 0) {
				/* A foreign object, or a surface with a window role, cannot become a cursor. */
				surface = kwl_find(object->client, surface_id);
				if (surface == NULL ||
				    surface->kind != KWL_SURFACE ||
				    surface->role != NULL ||
				    surface->sub_role != NULL)
					error = EPROTO;
			}

			/* Only the client the pointer is over sets the cursor (design D8). */
			if (error == 0 &&
			    object->client->server->pointer_surface != NULL &&
			    object->client->server->pointer_surface->client == object->client)
				set_cursor(object->client->server, object->client, surface, bytes);
		} else if (opcode == 1U && size == 0 && object->version >= RELEASE_VERSION) {
			/* release exists from version 3. */
			kwl_object_destroy(object);
			error = 0;
		}

		break;
	case KWL_KEYBOARD:
	case KWL_TOUCH:
		/* release, from version 3, is the only keyboard or touch request. */
		if (opcode == 0U && size == 0 && object->version >= RELEASE_VERSION) {
			kwl_object_destroy(object);
			error = 0;
		}

		break;
	default:
		/* The dispatcher routes only seat interfaces here. */
		break;
	}

	/* Reports a malformed or unsupported request. */
	if (error != 0)
		return error;

	/* Succeeded: the request has been applied exactly once. */
	return 0;
}

/*
 * Shows the compositor's arrow again (when the pointer goes to another client, or
 * the cursor surface goes).
 */
void
kwl_cursor_default(
	struct kwl_server *server)
{
	/* The arrow, shown (no client's surface or shape). */
	if (server->cursor_surface != NULL)
		server->cursor_surface->cursor_role = 0;
	server->cursor_surface = NULL;
	server->cursor_hidden = 0;
	server->cursor_shape = 0;
	server->cursor_client = NULL;
	server->dirty = 1;
}

/*
 * Moves input focus to the surface currently on the display.
 */
void
kwl_seat_focus(
	struct kwl_server *server)
{
	struct kwl_object *target;
	struct kwl_object *previous;
	int showing;

	/* A dying surface or a failed client cannot take focus. */
	target = server->front_surface;
	if (target != NULL) {
		/* Only a live surface of a healthy client is a focus candidate. */
		if (target->dead || target->client->fatal)
			target = NULL;
	}

	/* A popup holding the grab has the keyboard of its client's window (popup.c). */
	target = kwl_popup_focus(server, target);

	/* No client has the keyboard while a system dialog shows (system-dialog.c); it comes back when the dialog closes. */
	showing = kwl_system_dialog_showing();
	if (showing)
		target = NULL;

	/* A new focus: the old surface's keyboards hear leave before the new one's hear enter; the arrow comes back. */
	if (target != server->focus) {
		previous = server->focus;
		if (server->focus != NULL)
			send_leave(server->focus);
		kwl_cursor_default(server);

		/*
		 * The focus names the surface whose client's keyboard objects have
		 * all been told enter; it is cleared before that surface is freed.
		 */
		server->focus = target;
		if (target != NULL) {
			kwl_data_focus(server, target);
			kwl_primary_focus(server, target);
			send_enter(target);
		}

		/* The text inputs and the input method follow the focus (input-method.c). */
		kwl_ime_focus(server, previous);
	}

	/*
	 * Succeeded: the pointer follows (the focused window, or the surface of
	 * it under the pointer), unless the compositor's own screen took it
	 * (motion_taken_leave): entering the window under App Home again on
	 * every pass, to leave it at the next motion, made that window draw
	 * itself for each frame (2026-10-12, the Pi 4).
	 */
	if (!server->pointer_taken)
		kwl_seat_pointer_update(server);
}

/*
 * Moves the pointer to the surface that should hear it now: while a
 * popup's grab has the pointer, the surface of the grab's chain under it
 * (none outside the chain); otherwise the focused window.  Either way the
 * topmost sub-surface of that surface under the pointer takes it instead
 * (subsurface.c).  The surface it leaves hears leave, the new one enter.
 */
void
kwl_seat_pointer_update(
	struct kwl_server *server)
{
	struct kwl_object *base;
	struct kwl_object *target;
	struct kwl_object *deeper;
	int showing;

	/* A drag and drop has the pointer; its end gives it back (data.c, ws189-p002: a window brought forward by the bar's spring-loading hears no enter during it). */
	if (server->dnd_active)
		return;

	/* The surface the pointer belongs to: the grab's chain, or the focus. */
	if (server->pointer_grabbed) {
		base = kwl_popup_chain_at(server);
	} else {
		base = server->focus;
	}

	/* No surface has the pointer while a system dialog shows (system-dialog.c). */
	showing = kwl_system_dialog_showing();
	if (showing)
		base = NULL;

	/* Its sub-surface under the pointer, when there is one. */
	target = base;
	if (base != NULL) {
		deeper = kwl_subsurface_at(base, server->pointer_x, server->pointer_y);
		if (deeper != NULL)
			target = deeper;
	}

	/* An unchanged surface hears nothing. */
	if (target == server->pointer_surface)
		return;

	/* Succeeded: the last surface hears leave, the new one enter. */
	kwl_seat_pointer_move(server, server->pointer_surface, target);
	server->pointer_surface = target;
}

/*
 * Withdraws focus from a surface whose protocol identity is about to retire.
 */
void
kwl_seat_surface_gone(
	struct kwl_object *surface)
{
	struct kwl_server *server;
	struct kwl_object *window;

	/* Borrowed press and interactive origins cannot outlive this surface. */
	server = surface->client->server;
	if (server->press_surface == surface) {
		server->press_surface = NULL;
		server->press_button = 0U;
	}

	/* The operation is canceled when either its window or its press origin goes. */
	if (server->interactive_surface == surface || server->interactive_window == surface) {
		window = server->interactive_window;
		if (server->drag == window)
			server->drag = NULL;

		/* An origin subsurface may retire while its window still survives. */
		if (window != NULL && server->resize == window) {
			server->resize = NULL;
			window->resize_edges = 0U;
		}

		/* Neither a later release nor a later motion reuses the retired origin. */
		interactive_clear(server);
	}

	/* The surface the pointer is on: its pointers hear leave while the surface is still named. */
	if (server->pointer_surface == surface) {
		kwl_seat_pointer_move(server, surface, NULL);
		server->pointer_surface = NULL;
	}

	/* Only the focused surface has a keyboard to withdraw. */
	if (server->focus != surface)
		return;

	/* Leave still names the surface, because delete_id has not been queued yet. */
	send_leave(surface);
	server->focus = NULL;

	/* Succeeded: no seat state refers to the retiring surface. */
	return;
}

/*
 * Moves the pointer (only the pointer, not the keyboard) from one surface
 * to another: the pointers of the first's client hear leave, those of the
 * second's hear enter at the pointer's place (for the popups, popup.c).
 */
void
kwl_seat_pointer_move(
	struct kwl_server *server,
	struct kwl_object *from,
	struct kwl_object *to)
{
	struct kwl_object *object;
	uint32_t words[2];
	uint32_t serial;

	/* The surface the pointer leaves, when it was over one. */
	if (from != NULL && !from->dead) {
		words[0] = kwl_next_serial(server);
		words[1] = from->id;
		for (object = from->client->objects; object != NULL; object = object->next) {
			/* Only live pointers. */
			if (object->kind != KWL_POINTER || object->dead)
				continue;

			/* Leave, and from version 5 a frame closing it. */
			deliver(object->client, object->id, POINTER_LEAVE, words, sizeof(words));
			if (object->version >= POINTER_FRAME_VERSION)
				deliver(object->client, object->id, POINTER_FRAME, NULL, 0);
		}
	}

	/* The surface the pointer enters, when there is one. */
	if (to == NULL || to->dead)
		return;
	serial = kwl_next_serial(server);
	for (object = to->client->objects; object != NULL; object = object->next) {
		/* Only live pointers. */
		if (object->kind != KWL_POINTER || object->dead)
			continue;

		/* Enter at the pointer's place on the surface. */
		pointer_enter(object, to, serial);
	}
}

/*
 * Tells every bound seat that the set of open devices changed.
 */
void
kwl_seat_capabilities(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *object;
	uint32_t word;

	/* Every client with a seat binding learns the new capability bits. */
	word = server->seat_capabilities;
	for (client = server->clients; client != NULL; client = client->next) {
		/* Each live seat object of this client gets the same event. */
		for (object = client->objects; object != NULL; object = object->next) {
			/* Only seat objects carry capabilities. */
			if (object->kind != KWL_SEAT || object->dead)
				continue;

			/* Queue the new bits for this binding. */
			deliver(client, object->id, SEAT_CAPABILITIES, &word, sizeof(word));
		}
	}

	/* Succeeded: every seat binding has been told. */
	return;
}

/*
 * Reports the current pointer position to the focused client.
 */
void
kwl_seat_motion(
	struct kwl_server *server,
	uint32_t time)
{
	int taken;

	/* The compositor's own grabs and screens take the motion first. */
	taken = kwl_seat_motion_shell(server, time);
	if (taken) {
		/* The client loses the pointer to the compositor's own screens and menus (BUG-141). */
		motion_taken_leave(server);
		return;
	}

	/* Succeeded: otherwise the surface under the pointer hears it. */
	kwl_seat_motion_deliver(server, time);
}

/*
 * Gives the pointer's motion to the compositor's own grabs and screens (the lock
 * screen, a drag and drop, a resize, the glass look's moves and screens);
 * reports whether one of them took it.  A pen moving as the pointer passes
 * here first too (tablet.c).
 */
int
kwl_seat_motion_shell(
	struct kwl_server *server,
	uint32_t time)
{
	int fullscreen;
	int taken;
	int calm;

	/* The event's time, for whatever measures the pointer's speed (corner.c). */
	server->input_time = time;

	/*
	 * A window frame's resize arrow shows only where the glass look's
	 * windows take the pointer (shell.c): not before window mode, under a
	 * popup's grab, on the lock screen, or during a drag and drop.
	 */
	if (!server->glass ||
	    !server->windowed ||
	    server->popup_grab != NULL ||
	    server->locked ||
	    server->dnd_active)
		kwl_cursor_frame(server, 0U);

	/* The lock screen has the pointer: only its buttons light up (ws035-p102), and a press may be a swipe up (ws187-p002). */
	server->lock_input_ms = kwl_milliseconds();
	if (server->locked) {
		/* Lets the lock screen follow a press being swiped. */
		kwl_greeter_motion(server);

		/*
		 * Only what the pointer came onto or left is drawn again.  A far
		 * viewer's motion is not followed by the cursor's own damage
		 * (netdisp.c), so it draws the whole output.
		 */
		calm = 0;
		if (!server->input_lent)
			calm = kwl_hover_damage(server);
		if (!calm)
			server->dirty = 1;
		return 1;
	}

	/* The admin dialog takes every motion while it shows (admin-ask.c), and no frame shows its arrow. */
	taken = kwl_admin_ask_motion(server);
	if (taken) {
		kwl_cursor_frame(server, 0U);
		return 1;
	}

	/* The security key's dialog takes it the same way (key-ask-view.c). */
	taken = kwl_key_ask_motion(server);
	if (taken) {
		kwl_cursor_frame(server, 0U);
		return 1;
	}

	/* And the dialog that confirms the person (confirm-ask.c). */
	taken = kwl_confirm_ask_motion(server);
	if (taken) {
		kwl_cursor_frame(server, 0U);
		return 1;
	}

	/* The recording's panel, while open, or the cover of its area has the pointer; it sets its own cursor (record-panel.c). */
	taken = kwl_record_panel_motion(server);
	if (taken)
		return 1;

	/* A drag and drop has the pointer (data.c). */
	if (server->dnd_active) {
		kwl_data_drag_motion(server, time);
		return 1;
	}

	/* A window being resized follows the pointer (toplevel.c). */
	taken = kwl_toplevel_motion(server);
	if (taken)
		return 1;

	/* The glass look takes the motion it follows (not while a popup holds the grab). */
	if (server->glass && server->windowed && server->popup_grab == NULL) {
		fullscreen = kwl_glass_fullscreen_input(server);
		if (fullscreen) {
			/* Over a fullscreen window only the edges' gestures are the compositor's, and no frame shows its arrow (shell.c). */
			kwl_cursor_frame(server, 0U);
			taken = kwl_glass_edge_motion(server);
		} else {
			/* Elsewhere its windows' moves, screens, gestures and menus. */
			taken = kwl_glass_motion(server);
		}

		/* A shell operation consumed this event before ordinary client delivery. */
		if (taken)
			return 1;
	}

	/* The plain look's open popups and App Home take the motion they follow (not while a popup holds the grab). */
	if (!server->glass && server->windowed && server->popup_grab == NULL) {
		taken = kwl_plain_shell_motion(server);
		if (taken)
			return 1;
	}

	/* Succeeded: nothing of the compositor's took the motion. */
	return 0;
}

/*
 * Tells the surface under the pointer where the pointer is now.
 */
void
kwl_seat_motion_deliver(
	struct kwl_server *server,
	uint32_t time)
{
	struct kwl_object *object;
	struct kwl_object *target;
	uint32_t words[3];

	/* The surface under the pointer hears it (enter and leave as it changes); nobody without one. */
	server->pointer_taken = 0U;
	kwl_seat_pointer_update(server);
	target = server->pointer_surface;
	if (target == NULL)
		return;

	/* Motion carries a timestamp and the surface-local position in 24.8 fixed point, with the pointer's part between units. */
	words[0] = time;
	words[1] = (uint32_t)((server->pointer_x - target->x) * 256 + server->pointer_fraction_x);
	words[2] = (uint32_t)((server->pointer_y - target->y) * 256 + server->pointer_fraction_y);
	for (object = target->client->objects; object != NULL; object = object->next) {
		/* Only live pointer objects receive motion. */
		if (object->kind != KWL_POINTER || object->dead)
			continue;

		/* Queue the motion for this pointer. */
		deliver(object->client, object->id, POINTER_MOTION, words, sizeof(words));
	}

	/* Succeeded: the focused client knows where the pointer is. */
	return;
}

/*
 * Reports one pointer button press or release to the focused client.
 */
void
kwl_seat_button(
	struct kwl_server *server,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	int taken;

	/* A button while the Windows key is down: no tap of its own (ws142-p002). */
	if (state != 0U)
		kwl_super_tap_cancel(&server->super_tap);

	/* The compositor's own grabs, screens and title bars take the button first. */
	taken = kwl_seat_button_shell(server, time, button, state);
	if (taken)
		return;

	/* Succeeded: otherwise the surface under the pointer hears it. */
	kwl_seat_button_deliver(server, time, button, state);
}

/*
 * Records a pointer button and gives it to the compositor's own grabs, screens
 * and title bars; reports whether one of them took it.  A pen's touch
 * passes here first as BTN_LEFT (tablet.c).
 */
int
kwl_seat_button_shell(
	struct kwl_server *server,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	struct kwl_object *origin;
	struct kwl_object *window;
	uint32_t bit;
	int fullscreen;
	int taken;

	/* The event's time, for whatever measures the pointer's speed (corner.c). */
	server->input_time = time;

	/* The buttons held now, which a move or a resize a client asks for needs (toplevel.c). */
	bit = 0;
	if (button >= KWL_BUTTON_LEFT && button - KWL_BUTTON_LEFT < 32U)
		bit = 1U << (button - KWL_BUTTON_LEFT);
	if (state != 0U) {
		server->buttons_down |= bit;
	} else {
		server->buttons_down &= ~bit;
	}

	/* The release of a press the plain look's bar took is the bar's, whatever takes the buttons after it. */
	taken = kwl_plain_bar_release(server, button, state);
	if (taken)
		return 1;

	/*
	 * A matching physical release is retired after delivery (kwl_seat_button_deliver)
	 * so that a release over the titlebar/bar still reaches the pressed surface.
	 */

	/* Canceled operations retain no client release destination. */
	window = server->interactive_window;
	if (window != NULL &&
	    server->drag != window &&
	    server->resize != window)
		interactive_clear(server);

	/* The lock screen takes every button (ws035-p102). */
	server->lock_input_ms = kwl_milliseconds();
	if (server->locked) {
		/* The lock owns this input; retire any client operation destination. */
		interactive_clear(server);
		(void)kwl_greeter_button(server, button, state);
		return 1;
	}

	/* The admin dialog takes every button while it shows (admin-ask.c). */
	taken = kwl_admin_ask_button(server, button, state);
	if (taken) {
		interactive_clear(server);
		return 1;
	}

	/* The security key's dialog too (key-ask-view.c). */
	taken = kwl_key_ask_button(server, button, state);
	if (taken) {
		interactive_clear(server);
		return 1;
	}

	/* And the dialog that confirms the person (confirm-ask.c). */
	taken = kwl_confirm_ask_button(server, button, state);
	if (taken) {
		interactive_clear(server);
		return 1;
	}

	/* The recording's panel, while open, takes the buttons, and the releases of the presses it took (record-panel.c). */
	taken = kwl_record_panel_button(server, button, state);
	if (taken) {
		interactive_clear(server);
		return 1;
	}

	/* The bar's screen recording mark takes a press on it, which stops the recording, and its release (recording-bar.c). */
	taken = kwl_record_mark_button(server, button, state);
	if (taken) {
		interactive_clear(server);
		return 1;
	}

	/* A drag and drop takes the buttons; the release of the last one ends it (data.c). */
	if (server->dnd_active) {
		/* Drag-and-drop ownership supersedes a previous window operation. */
		interactive_clear(server);
		if (state == 0U && server->buttons_down == 0U)
			kwl_data_drag_release(server);
		return 1;
	}

	/* Only the initiating button can end a client-requested window operation. */
	window = server->interactive_window;
	if (window != NULL) {
		if (state != 0U || button != server->interactive_button)
			return 1;

		/* Keep the live origin locally and retire ownership before any emission. */
		origin = server->interactive_surface;
		interactive_clear(server);

		/* The original resize or move finishes through its existing shell contract. */
		if (server->resize == window) {
			taken = kwl_toplevel_button(server, state);
		} else {
			kwl_glass_toplevel_move_end(server, window);
		}

		/* The matching release reaches the original client even outside its window. */
		(void)pointer_button(origin, time, button, state, 1U);

		/* Consumed: ordinary hit-based delivery must not duplicate the release. */
		return 1;
	}

	/* A window being resized takes the buttons until the release ends the resize (toplevel.c). */
	taken = kwl_toplevel_button(server, state);
	if (taken)
		return 1;

	/* A release for a button pressed on a client surface always goes to that surface. */
	if (state == 0U && server->press_surface != NULL &&
	    button == server->press_button)
		return 0;

	/* While a popup holds the grab, a press outside its chain closes the popups (popup.c). */
	taken = kwl_popup_button(server, button, state);
	if (taken)
		return 1;

	/* The plain look's bar, App Home and open popups take the buttons they act on (not while a popup holds the grab). */
	if (!server->glass && server->windowed && server->popup_grab == NULL) {
		taken = kwl_plain_shell_button(server, button, state);
		if (taken)
			return 1;
	}

	/* The glass look takes the buttons it acts on (not while a popup holds the grab). */
	if (server->glass && server->windowed && server->popup_grab == NULL) {
		fullscreen = kwl_glass_fullscreen_input(server);
		if (fullscreen) {
			/* Over a fullscreen window only the edges' gestures take their buttons (shell.c). */
			taken = kwl_glass_edge_button(server, button, state);
		} else {
			/* Elsewhere the title bars, the frames and the desktop. */
			taken = kwl_glass_button(server, button, state);
		}

		/* A shell operation consumed this event before ordinary client delivery. */
		if (taken)
			return 1;
	}

	/* Succeeded: nothing of the compositor's took the button. */
	return 0;
}

/*
 * Tells the surface under the pointer about one button press or release.
 */
void
kwl_seat_button_deliver(
	struct kwl_server *server,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	struct kwl_object *target;
	uint32_t serial;

	/* The ordinary event goes to the current pointer surface, or the pressed surface on release. */
	server->pointer_taken = 0U;
	kwl_seat_pointer_update(server);
	target = server->pointer_surface;
	if (state == 0U &&
	    server->press_surface != NULL && button == server->press_button)
		target = server->press_surface;
	if (state == 0U && button == server->press_button) {
		server->press_surface = NULL;
		server->press_button = 0U;
	}
	if (target == NULL)
		return;

	/* Reuses the same event payload and serial ownership as interactive release. */
	serial = pointer_button(target, time, button, state, 0U);
	if (serial == 0U)
		return;

	/* A delivered press authorizes requests from this live client's actual button, which start where it was pressed. */
	if (state != 0U) {
		kwl_key_ask_pressed(target);
		server->press_serial = serial;
		server->press_surface = target;
		server->press_button = button;
		server->press_x = server->pointer_x;
		server->press_y = server->pointer_y;
		kwl_ping_send(target->client);
	}

	/* Succeeded: the focused client has heard the button. */
	return;
}

/*
 * Reports wheel scrolling to the focused client.
 *
 * The counts are in Wayland direction: positive vertical scrolls down and
 * positive horizontal scrolls right.  Each notch is WHEEL_STEP units.
 */
void
kwl_seat_axis(
	struct kwl_server *server,
	uint32_t time,
	int32_t vertical,
	int32_t horizontal)
{
	/* The notches, and their distance in 24.8 fixed point, from a wheel. */
	seat_axis(server, time, vertical, horizontal, vertical * WHEEL_STEP * 256, horizontal * WHEEL_STEP * 256, AXIS_SOURCE_WHEEL);
}

/*
 * Reports two fingers' scrolling on a touch pad to the focused client, in
 * logical pixels in 24.8 fixed point: the client hears them as the fingers
 * move, with the finger as their source, and the end of the scrolling as
 * axis_stop (kwl_seat_axis_stop).  The whole notches are the desktop's own
 * uses' (App Home's pages, the volume, the tabs).
 */
void
kwl_seat_axis_finger(
	struct kwl_server *server,
	uint32_t time,
	int32_t vertical,
	int32_t horizontal,
	int32_t vertical_fixed,
	int32_t horizontal_fixed)
{
	/* The notches for the desktop, the distance for the client. */
	seat_axis(server, time, vertical, horizontal, vertical_fixed, horizontal_fixed, AXIS_SOURCE_FINGER);
}

/*
 * Tells the client under the pointer that two fingers have come to the
 * touch pad (wl_pointer.axis of nothing on both axes, from the finger,
 * version 5 pointers): content that glides there stops.  The desktop's own
 * uses of the wheel hear nothing of it.
 */
void
kwl_seat_axis_rest(
	struct kwl_server *server,
	uint32_t time)
{
	struct kwl_object *object;
	struct kwl_object *target;
	uint32_t words[3];
	uint32_t word;

	/* A drag and drop takes no scrolling. */
	if (server->dnd_active)
		return;

	/* The surface the pointer is on; without one nobody glides there. */
	target = server->pointer_surface;
	if (target == NULL)
		return;

	/* Each version 5 pointer hears the source and no distance on both axes, then the frame's end. */
	for (object = target->client->objects; object != NULL; object = object->next) {
		/* Only live pointer objects of version 5 or later. */
		if (object->kind != KWL_POINTER || object->dead)
			continue;
		if (object->version < POINTER_FRAME_VERSION)
			continue;

		/* The finger is the source. */
		word = AXIS_SOURCE_FINGER;
		deliver(object->client, object->id, POINTER_AXIS_SOURCE, &word, sizeof(word));

		/* No distance on each axis. */
		words[0] = time;
		words[1] = AXIS_VERTICAL;
		words[2] = 0;
		deliver(object->client, object->id, POINTER_AXIS, words, sizeof(words));
		words[1] = AXIS_HORIZONTAL;
		deliver(object->client, object->id, POINTER_AXIS, words, sizeof(words));
	}

	/* The group of events ends. */
	kwl_seat_frame(server);
}

/*
 * Tells the client under the pointer that two fingers' scrolling has ended
 * (wl_pointer.axis_stop on both axes, version 5 pointers): its content may
 * fly on from there (BUG-211).
 */
void
kwl_seat_axis_stop(
	struct kwl_server *server,
	uint32_t time)
{
	struct kwl_object *object;
	struct kwl_object *target;
	uint32_t words[2];
	uint32_t word;

	/* The surface the pointer is on; without one nobody heard the scrolling. */
	target = server->pointer_surface;
	if (target == NULL)
		return;

	/* Each version 5 pointer hears the source and the end of both axes, then the frame's end. */
	for (object = target->client->objects; object != NULL; object = object->next) {
		/* Only live pointer objects of version 5 or later. */
		if (object->kind != KWL_POINTER || object->dead)
			continue;
		if (object->version < POINTER_FRAME_VERSION)
			continue;

		/* The finger was the source. */
		word = AXIS_SOURCE_FINGER;
		deliver(object->client, object->id, POINTER_AXIS_SOURCE, &word, sizeof(word));

		/* The end on each axis. */
		words[0] = time;
		words[1] = AXIS_VERTICAL;
		deliver(object->client, object->id, POINTER_AXIS_STOP, words, sizeof(words));
		words[1] = AXIS_HORIZONTAL;
		deliver(object->client, object->id, POINTER_AXIS_STOP, words, sizeof(words));
	}

	/* The group of events ends. */
	kwl_seat_frame(server);
	printf("KWL AXIS stop\n");
}

/*
 * Scrolls: the desktop's own uses of the wheel first (by whole notches),
 * then the surface under the pointer (by distance in 24.8 fixed point, with
 * its source; a wheel's notches as discrete steps too).
 */
static void
seat_axis(
	struct kwl_server *server,
	uint32_t time,
	int32_t vertical,
	int32_t horizontal,
	int32_t vertical_fixed,
	int32_t horizontal_fixed,
	uint32_t source)
{
	struct kwl_object *object;
	struct kwl_object *target;
	uint32_t words[3];
	uint32_t word;
	int taken;
	int held;
	int covers;

	/* The wheel while the Windows key is down: no tap of its own. */
	kwl_super_tap_cancel(&server->super_tap);

	/* The wheel turned up on the lock screen may open it; a touch pad's fingers are counted by input.c. */
	server->lock_input_ms = kwl_milliseconds();
	if (server->locked) {
		/* Counts the notches of a wheel; a touch pad's fingers are not notches. */
		if (source == AXIS_SOURCE_WHEEL)
			kwl_greeter_wheel(server, vertical);
		return;
	}

	/* The wheel goes nowhere while a system dialog holds the input (system-dialog.c). */
	held = kwl_system_dialog_holds(server);
	if (held)
		return;

	/* Nor under the cover of a recording's area (record-panel.c). */
	covers = kwl_record_panel_covers();
	if (covers)
		return;

	/* The wheel does nothing during a drag and drop. */
	if (server->dnd_active)
		return;

	/* The system indicator's popup, while open, takes the wheel and a touch pad's fingers (status-input.c). */
	taken = kwl_status_panel_axis(server, vertical, horizontal, vertical_fixed, horizontal_fixed, source);
	if (taken)
		return;

	/* App Home, while it shows, turns its pages with the wheel. */
	taken = kwl_home_axis(server, vertical, horizontal);
	if (taken)
		return;

	/* The volume's icon (and its open popup) takes the wheel (volume.c). */
	taken = kwl_volume_axis(server, vertical, horizontal);
	if (taken)
		return;

	/* A tab strip under the pointer scrolls with it (titlebar-shell.c). */
	if (server->glass) {
		taken = kwl_titlebar_axis(server, vertical, horizontal);
		if (taken)
			return;
	}

	/* Scrolling goes to the surface the pointer is on; without one it reaches nobody. */
	target = server->pointer_surface;
	if (target == NULL)
		return;

	/* Each pointer hears the source first, then per-axis discrete steps (a wheel's) and values. */
	for (object = target->client->objects; object != NULL; object = object->next) {
		/* Only live pointer objects receive scrolling. */
		if (object->kind != KWL_POINTER || object->dead)
			continue;

		/* Version 5 pointers learn what produced this frame's scrolling. */
		if (object->version >= POINTER_FRAME_VERSION) {
			word = source;
			deliver(object->client, object->id, POINTER_AXIS_SOURCE, &word, sizeof(word));
		}

		/* Vertical scrolling: a wheel's discrete count first, then the value. */
		if (vertical_fixed != 0) {
			/* The discrete count must precede its axis value in the same frame. */
			if (source == AXIS_SOURCE_WHEEL && vertical != 0 && object->version >= POINTER_FRAME_VERSION) {
				words[0] = AXIS_VERTICAL;
				words[1] = (uint32_t)vertical;
				deliver(object->client, object->id, POINTER_AXIS_DISCRETE, words, 2U * sizeof(uint32_t));
			}

			/* The value is the scroll distance in surface units as 24.8 fixed point. */
			words[0] = time;
			words[1] = AXIS_VERTICAL;
			words[2] = (uint32_t)vertical_fixed;
			deliver(object->client, object->id, POINTER_AXIS, words, sizeof(words));
		}

		/* Horizontal scrolling follows the same pattern on the other axis. */
		if (horizontal_fixed != 0) {
			/* The discrete count must precede its axis value in the same frame. */
			if (source == AXIS_SOURCE_WHEEL && horizontal != 0 && object->version >= POINTER_FRAME_VERSION) {
				words[0] = AXIS_HORIZONTAL;
				words[1] = (uint32_t)horizontal;
				deliver(object->client, object->id, POINTER_AXIS_DISCRETE, words, 2U * sizeof(uint32_t));
			}

			/* The value is the scroll distance in surface units as 24.8 fixed point. */
			words[0] = time;
			words[1] = AXIS_HORIZONTAL;
			words[2] = (uint32_t)horizontal_fixed;
			deliver(object->client, object->id, POINTER_AXIS, words, sizeof(words));
		}
	}

	/* Succeeded: the focused client has heard the scrolling. */
	return;
}

/*
 * Ends the pointer's grabs (WS217: the angle an output shows changes, and
 * the pointer goes to its own physical point, another logical point): a
 * resize ends at its last size, a window's move and an arrangement's swap
 * where they are, and a client's window operation forgets its button; the
 * button still held reaches a client later as an ordinary release.
 */
void
kwl_seat_grabs_end(
	struct kwl_server *server)
{
	unsigned grabs;
	int swapped;

	/* A client's operation keeps no destination for the release. */
	grabs = 0U;
	if (server->interactive_window != NULL)
		grabs++;
	interactive_clear(server);

	/* A resize, told its last size. */
	if (server->resize != NULL) {
		(void)kwl_toplevel_button(server, 0U);
		grabs++;
	}

	/* A window's move, where it is. */
	if (server->drag != NULL) {
		kwl_glass_toplevel_move_end(server, server->drag);
		grabs++;
	}

	/* An arrangement's swap, where it is. */
	swapped = kwl_arrange_move_end(server);
	if (swapped)
		grabs++;

	/* Succeeded: the tests read how many ended. */
	printf("KWL SEAT grabs end grabs=%u\n", grabs);
}

/*
 * Ends one group of pointer events for version 5 pointers of the focused client.
 */
void
kwl_seat_frame(
	struct kwl_server *server)
{
	struct kwl_object *object;
	struct kwl_object *target;

	/* A frame goes to the surface the pointer is on; without one it reaches nobody. */
	target = server->pointer_surface;
	if (target == NULL)
		return;

	/* Pointers older than version 5 have no frame event. */
	for (object = target->client->objects; object != NULL; object = object->next) {
		/* Only live version 5 pointers are told where a group ends. */
		if (object->kind != KWL_POINTER ||
		    object->dead ||
		    object->version < POINTER_FRAME_VERSION)
			continue;

		/* Queue the frame for this pointer. */
		deliver(object->client, object->id, POINTER_FRAME, NULL, 0);
	}

	/* Succeeded: the group is closed. */
	return;
}

/*
 * Reports one key press or release to the focused client.
 */
void
kwl_seat_key(
	struct kwl_server *server,
	uint32_t time,
	uint32_t key,
	uint32_t state)
{
	uint32_t others;
	int tapped;
	int taken;
	int confirmed;
	int secret;
	int hidden;
	int shown;
	int shortcut;
	char character;

	/* A key pressed while a secret is typed is marked, so that its release stays out of the log too. */
	secret = kwl_input_unknown(server);
	kwl_secret_key(&server->secret_keys, key, state, secret);

	/* When the key came to the seat, and its event's time (ms), for the key's latency (the per-frame lines). */
	hidden = kwl_input_key_hidden(server, key);
	if (server->log_frames && !hidden) {
		/* Which key only when the typed texts are asked for: it tells what was typed. */
		shown = typed_log_shown();
		if (shown)
			printf("KWL KEY in key=%u state=%u time_ms=%u at_us=%llu\n", key, state, time, (unsigned long long)kwl_log_us());
		else
			printf("KWL KEY in state=%u time_ms=%u at_us=%llu\n", state, time, (unsigned long long)kwl_log_us());
	}

	/* The release of a key a titlebar's field or a menu's shortcut repeats ends the repeat, whatever takes the release. */
	if (state == 0U) {
		kwl_titlebar_key_released(key);
		kwl_menu_key_released(key);
	}

	/*
	 * The volume keys are the desktop's wherever the focus is, under a
	 * dialog and on the lock screen too, and reach no client (volume.c);
	 * one pressed while Super is held makes Super no tap.
	 */
	taken = kwl_volume_media_key(server, key, state);
	if (taken) {
		/* Pressed with Super held, it makes the release of Super no tap. */
		if (state == 1U)
			kwl_super_tap_cancel(&server->super_tap);
		return;
	}

	/*
	 * The light keys are the desktop's too, under a dialog and on the lock
	 * and login screens, and reach no client (displays-shell.c).
	 */
	taken = kwl_displays_key(server, key, state);
	if (taken) {
		/* A key of the person's: the screen's idle time starts over. */
		server->lock_input_ms = kwl_milliseconds();
		if (state == 1U)
			kwl_super_tap_cancel(&server->super_tap);
		return;
	}

	/*
	 * The admin dialog takes every key while it shows (admin-ask.c), before
	 * the input method and the desktop's own keys; Super+L still locks the
	 * screen, and the lock cancels the dialog.
	 */
	taken = kwl_admin_ask_key(server, key, state);
	if (taken) {
		/* Super+L: the lock screen comes, and closes the dialog. */
		if (key == SEAT_KEY_L &&
		    state != 0U &&
		    (server->modifiers & SEAT_MODIFIER_SUPER) != 0U)
			(void)kwl_lock(server, "key");
		return;
	}

	/* The security key's dialog the same way (key-ask-view.c). */
	taken = kwl_key_ask_key(server, key, state);
	if (taken) {
		/* A key of the person's: the screen's idle time starts over. */
		server->lock_input_ms = kwl_milliseconds();
		if (key == SEAT_KEY_L &&
		    state != 0U &&
		    (server->modifiers & SEAT_MODIFIER_SUPER) != 0U)
			(void)kwl_lock(server, "key");
		return;
	}

	/* The dialog that confirms the person the same way (confirm-ask.c). */
	taken = kwl_confirm_ask_key(server, key, state);
	if (taken) {
		/* A key of the person's: the screen's idle time starts over. */
		server->lock_input_ms = kwl_milliseconds();
		if (key == SEAT_KEY_L &&
		    state != 0U &&
		    (server->modifiers & SEAT_MODIFIER_SUPER) != 0U)
			(void)kwl_lock(server, "key");
		return;
	}

	/*
	 * App Home, while it shows, takes every key (home.c), and so does an
	 * open menu (menu-shell.c), then a titlebar's text field with the
	 * keyboard (titlebar-shell.c); the compositor's shortcuts come next
	 * (shell.c), then the focused window's menu: F10 and its shortcuts,
	 * then the keys of its tabs (titlebar-shell.c).  Esc gives up a drag
	 * and drop first (data.c).  The input method (input-method.c) takes
	 * Alt+Space before all of these, and the keys of a text input it
	 * serves after the compositor's shortcuts (before the menu's while text is
	 * being composed).
	 */
	if (server->dnd_active && key == SEAT_KEY_ESC && state != 0U) {
		kwl_data_drag_cancel(server);
		return;
	}

	/* A key typed commits the on-screen keyboard's reading first (keyboard.c, ws102-p026). */
	confirmed = kwl_keyboard_key_typed(server, key, state);

	/*
	 * The Windows key pressed alone opens or closes App Home, the right one
	 * the system indicator's popup, not on the lock or the login screen;
	 * every key is followed (so Super+L is no tap).
	 */
	others = server->modifiers & (SEAT_MODIFIER_SHIFT | SEAT_MODIFIER_CONTROL | SEAT_MODIFIER_ALT);
	tapped = kwl_super_tap_key(&server->super_tap, key, state, others, kwl_milliseconds());
	if (tapped &&
	    server->glass &&
	    !server->locked &&
	    !server->greeter)
		seat_super_tapped(server, key);

	/* The plain look's tap does the same, once its bar is up (Home brings the bar over a fullscreen window). */
	if (tapped &&
	    !server->glass &&
	    !server->locked &&
	    !server->greeter &&
	    kwl_plain_bar_top(server) != 0 &&
	    server->plain_bar.ready)
		seat_super_tapped(server, key);

	/*
	 * The Windows key itself is the desktop's and reaches no client (the
	 * 2026-10-05 user decision D9, plan/ws142/phase001); the modifier mask
	 * the clients hear with other keys still carries it (input.c).
	 */
	if (key == KWL_SUPER_TAP_LEFT || key == KWL_SUPER_TAP_RIGHT) {
		if (!server->locked && !server->greeter)
			return;
	}

	/*
	 * A character typed with Super held is a shortcut: the fields of the lock
	 * screen and the login screen do not get it (Super+L leaves no "l" there).
	 */
	character = kwl_typed_character(key, server->modifiers, server->locked_modifiers);
	shortcut = (server->modifiers & SEAT_MODIFIER_SUPER) != 0U && character != 0;

	/* The lock screen takes every key; Super+L locks a session (ws035-p102). */
	server->lock_input_ms = kwl_milliseconds();
	if (server->locked) {
		if (!shortcut)
			(void)kwl_greeter_key(server, key, state);
		return;
	}

	/* Super+L locks it. */
	if (key == SEAT_KEY_L && state != 0U && (server->modifiers & SEAT_MODIFIER_SUPER) != 0U) {
		taken = kwl_lock(server, "key");
		if (taken)
			return;
	}

	/* The login screen takes every key; it has no clients to give one to (greeter.c). */
	if (server->greeter) {
		if (!shortcut)
			(void)kwl_greeter_key(server, key, state);
		return;
	}

	/* Super+A opens or closes the system indicator's popup, for a keyboard without a right Super; its repeats and its release are taken. */
	{
		static int status_key_eaten;
		if (key == SEAT_KEY_A && state != 1U && status_key_eaten) {
			if (state == 0U)
				status_key_eaten = 0;
			return;
		}
		if (key == SEAT_KEY_A && state == 1U && (server->modifiers & SEAT_MODIFIER_SUPER) != 0U) {
			status_key_eaten = 1;
			seat_status_toggle(server);
			return;
		}

		/* As for S below: a press that goes on keeps its release. */
		if (key == SEAT_KEY_A && state == 1U)
			status_key_eaten = 0;
	}

	/* Shift+Super+S captures a full-screen screenshot. */
	{
		static int screenshot_key_eaten;
		if (key == SEAT_KEY_S && state == 0U && screenshot_key_eaten) {
			screenshot_key_eaten = 0;
			return;
		}
		if (key == SEAT_KEY_S && state != 0U &&
		    (server->modifiers & (SEAT_MODIFIER_SUPER | SEAT_MODIFIER_SHIFT |
		    SEAT_MODIFIER_CONTROL | SEAT_MODIFIER_ALT)) ==
		    (SEAT_MODIFIER_SUPER | SEAT_MODIFIER_SHIFT)) {
			screenshot_key_eaten = 1;
			kwl_screenshot_trigger(server);
			return;
		}

		/* A press that goes on keeps its release (one taken before may have gone to the lock screen). */
		if (key == SEAT_KEY_S && state != 0U)
			screenshot_key_eaten = 0;
	}

	/* Shift+Super+R opens the screen recording's panel, or cancels or stops a recording (record.c); the press and its release are taken. */
	{
		static int record_key_eaten;
		if (key == SEAT_KEY_R && state == 0U && record_key_eaten) {
			record_key_eaten = 0;
			return;
		}
		if (key == SEAT_KEY_R && state != 0U &&
		    (server->modifiers & (SEAT_MODIFIER_SUPER | SEAT_MODIFIER_SHIFT |
		    SEAT_MODIFIER_CONTROL | SEAT_MODIFIER_ALT)) ==
		    (SEAT_MODIFIER_SUPER | SEAT_MODIFIER_SHIFT)) {
			record_key_eaten = 1;
			kwl_record_toggle(server, "key");
			return;
		}

		/* As for S: a press that goes on keeps its release. */
		if (key == SEAT_KEY_R && state != 0U)
			record_key_eaten = 0;
	}

	/* The recording's panel takes the keys while open, and Esc gives its count up (record-panel.c). */
	taken = kwl_record_panel_key(server, key, state);
	if (taken)
		return;

	/* The input method's keys come first: Alt+Space, and a release whose press went to it (input-method.c). */
	taken = kwl_ime_key_early(server, time, key, state);
	if (taken)
		return;

	/* The glass look's own keys, in that order (Home's search first to the input method serving it, ws090-p022). */
	if (server->glass) {
		if (kwl_bar_popups_take_esc_release(key, state))
			return;
		taken = kwl_ime_home_key(server, time, key, state);
		if (taken)
			return;
		taken = kwl_home_key(server, key, state);
		if (taken)
			return;
		taken = kwl_network_key(server, key, state);
		if (taken)
			return;
		taken = kwl_bluetooth_key(server, key, state);
		if (taken)
			return;
		taken = kwl_cloud_key(server, key, state);
		if (taken)
			return;
		taken = kwl_power_menu_key(server, key, state);
		if (taken)
			return;
		taken = kwl_arrange_key(server, key, state);
		if (taken)
			return;
		taken = kwl_menu_grab_key(server, key, state);
		if (taken)
			return;
		taken = kwl_ime_field_key(server, time, key, state);
		if (taken) {
			seat_key_pressed(server, state);
			return;
		}

		/* A titlebar's field with the keyboard is typed in as its window is. */
		taken = kwl_titlebar_key(server, key, state);
		if (taken) {
			seat_key_pressed(server, state);
			return;
		}

		/* The compositor's shortcuts (shell.c). */
		taken = kwl_glass_key(server, key, state);
		if (taken)
			return;
		taken = kwl_ime_key_grab(server, time, key, state, 1);
		if (taken) {
			seat_key_pressed(server, state);
			return;
		}

		/* A key the menu took is done. */
		taken = kwl_menu_key(server, key, state);
		if (taken)
			return;

		/* A key of the window's tabs is the person's input there too. */
		taken = kwl_titlebar_tab_key(server, key, state);
		if (taken) {
			seat_key_pressed(server, state);
			return;
		}
	} else {
		/* The plain look's open popups and App Home. */
		taken = kwl_plain_shell_key(server, time, key, state);
		if (taken)
			return;
	}

	/* An Enter that committed the on-screen keyboard's reading does nothing else. */
	if (confirmed) {
		seat_key_pressed(server, state);
		return;
	}

	/* The input method takes the key while it serves a text input (input-method.c). */
	taken = kwl_ime_key_grab(server, time, key, state, 0);
	if (taken) {
		seat_key_pressed(server, state);
		return;
	}

	/* The focused client hears the key. */
	seat_key_pressed(server, state);
	kwl_seat_key_deliver(server, time, key, state);
}

/* Counts a key press that goes to the focused window, its input method or its client, as the person's input there (key-ask.c). */
static void
seat_key_pressed(
	struct kwl_server *server,
	uint32_t state)
{
	/* Only a press, and only with a window to count it for. */
	if (state == 1U && server->focus != NULL)
		kwl_key_ask_pressed(server->focus);
}

/* Does what a Super pressed alone does: the right one the popup, the left one App Home. */
static void
seat_super_tapped(
	struct kwl_server *server,
	uint32_t key)
{
	/* The right Super is the system indicator's. */
	if (key == KWL_SUPER_TAP_RIGHT) {
		printf("KWL SUPER status\n");
		seat_status_toggle(server);
		return;
	}

	/* The left one App Home's. */
	printf("KWL SUPER home\n");
	kwl_home_toggle(server, "super");
}

/*
 * Opens or closes the system indicator's popup for a key: App Home goes
 * first.  Nothing happens under the cover of a recording's area, and no popup
 * opens while a window is dragged.
 */
static void
seat_status_toggle(
	struct kwl_server *server)
{
	int covers;
	int open;

	/* The cover of a recording's area holds the screen (record-panel.c). */
	covers = kwl_record_panel_covers();
	if (covers)
		return;

	/* A window being moved keeps a closed popup closed. */
	open = kwl_status_panel_is_open();
	if (!open && server->drag != NULL)
		return;

	/* The popup comes on its controls, or goes. */
	kwl_home_dismiss(server, "status");
	kwl_status_panel_toggle(server, KWL_STATUS_CONTROLS, "key");
}

/*
 * Sends one key press or release to the focused client's keyboards.
 */
void
kwl_seat_key_deliver(
	struct kwl_server *server,
	uint32_t time,
	uint32_t key,
	uint32_t state)
{
	struct kwl_object *object;
	uint32_t words[4];
	int hidden;
	int shown;

	/* A key without focus reaches nobody. */
	if (server->focus == NULL)
		return;

	/* The key event carries a new serial, the time, the evdev key code and the state. */
	words[0] = kwl_next_serial(server);
	words[1] = time;
	words[2] = key;
	words[3] = state;
	for (object = server->focus->client->objects; object != NULL; object = object->next) {
		/* Only live keyboard objects receive keys. */
		if (object->kind != KWL_KEYBOARD || object->dead)
			continue;

		/* Queue the key for this keyboard. */
		deliver(object->client, object->id, KEYBOARD_KEY, words, sizeof(words));
	}

	/* When the key went to the client, for the key's latency (the per-frame lines). */
	hidden = kwl_input_key_hidden(server, key);
	if (server->log_frames && !hidden) {
		/* Which key only when the typed texts are asked for. */
		shown = typed_log_shown();
		if (shown)
			printf("KWL KEY to=client key=%u state=%u at_us=%llu\n", key, state, (unsigned long long)kwl_log_us());
		else
			printf("KWL KEY to=client state=%u at_us=%llu\n", state, (unsigned long long)kwl_log_us());
	}

	/* Succeeded: the focused client has heard the key. */
	return;
}

/*
 * Reports the depressed modifier mask in server->modifiers to the focused client.
 */
void
kwl_seat_modifiers(
	struct kwl_server *server)
{
	struct kwl_object *object;
	uint32_t serial;

	/* The input method's keyboard grab hears the modifiers too (input-method.c). */
	kwl_ime_modifiers(server);

	/* A modifier change without focus reaches nobody; enter will carry it later. */
	if (server->focus == NULL)
		return;

	/* One serial covers the modifier report on every keyboard of the client. */
	serial = kwl_next_serial(server);
	for (object = server->focus->client->objects; object != NULL; object = object->next) {
		/* Only live keyboard objects receive modifiers. */
		if (object->kind != KWL_KEYBOARD || object->dead)
			continue;

		/* Queue the new modifier state for this keyboard. */
		keyboard_modifiers(object, serial);
	}

	/* Succeeded: the focused client knows the modifier state. */
	return;
}

/*
 * Tells every keyboard of version 4 or later the repeat again, after the
 * settings changed it (WS135): a running application repeats held keys at
 * the new rate from now on, not only a keyboard bound later.
 */
void
kwl_seat_repeat_changed(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *object;
	int32_t repeat[2];

	/* Builds wl_keyboard.repeat_info's arguments: the rate, then the delay. */
	repeat[0] = server->repeat_rate;
	repeat[1] = server->repeat_delay_ms;

	/* Visits every client that is still served. */
	for (client = server->clients;
	     client != NULL;
	     client = client->next) {
		/* A client already failed is not written to again. */
		if (client->fatal)
			continue;

		/* Tells each live keyboard of the client that knows repeat_info. */
		for (object = client->objects;
		     object != NULL;
		     object = object->next) {
			/* Only a live keyboard is told. */
			if (object->kind != KWL_KEYBOARD || object->dead)
				continue;

			/* A keyboard bound before version 4 has no repeat_info. */
			if (object->version < KEYBOARD_REPEAT_VERSION)
				continue;

			/* Sends the new repeat. */
			deliver(client, object->id, KEYBOARD_REPEAT_INFO, repeat, sizeof(repeat));
		}
	}
}

/*
 * Sends the active XKB keymap to every live keyboard when the layout changes.
 */
void
kwl_seat_keymap_changed(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *object;

	for (client = server->clients;
	     client != NULL;
	     client = client->next) {
		if (client->fatal)
			continue;

		for (object = client->objects;
		     object != NULL;
		     object = object->next) {
			if (object->kind != KWL_KEYBOARD || object->dead)
				continue;

			(void)keyboard_keymap(object);
		}
	}
}

/* Creates a pointer, keyboard or touch object and introduces it to the current focus. */
static int
create_device(
	struct kwl_object *seat,
	enum kwl_kind kind,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_object *device;
	struct kwl_server *server;
	int32_t repeat[2];
	uint32_t id;
	uint32_t serial;
	int error;

	/* The constructor carries exactly one new_id. */
	if (size != 4U)
		return EPROTO;

	/* The child inherits the seat's negotiated version. */
	memcpy(&id, bytes, sizeof(id));
	device = kwl_create(seat->client, id, kind, seat->version);
	if (device == NULL)
		return EPROTO;

	/* A keyboard first learns that no keymap applies: keys are evdev codes. */
	if (kind == KWL_KEYBOARD) {
		/* The keymap event must carry a descriptor even when there is no keymap. */
		error = keyboard_keymap(device);
		if (error != 0)
			return error;

		/*
		 * Version 4 keyboards are told how to repeat a held key themselves
		 * (the compositor does not): 25 keys a second after 400 ms (ws035-p078),
		 * or the user's preferences (ws089-p007, main.c and preferences.c).
		 */
		if (device->version >= KEYBOARD_REPEAT_VERSION) {
			repeat[0] = seat->client->server->repeat_rate;
			repeat[1] = seat->client->server->repeat_delay_ms;
			deliver(device->client, device->id, KEYBOARD_REPEAT_INFO, repeat, sizeof(repeat));
		}
	}

	/* A pointer created while the pointer is on one of its client's surfaces is entered there at once. */
	server = seat->client->server;
	if (kind == KWL_POINTER &&
	    server->pointer_surface != NULL &&
	    server->pointer_surface->client == seat->client) {
		serial = kwl_next_serial(server);
		pointer_enter(device, server->pointer_surface, serial);
	}

	/* A keyboard created while its client has the focus is entered at once (the others already were). */
	if (kind == KWL_KEYBOARD &&
	    server->focus != NULL &&
	    server->focus->client == seat->client) {
		serial = kwl_next_serial(server);
		keyboard_enter(device, server->focus, serial);
	}

	/* The test log records which input objects each client holds. */
	report_seat(seat->client);

	/* Succeeded: the client owns the new input object. */
	return 0;
}

/* Queues one event and marks the client failed when the queue refuses it. */
static void
deliver(
	struct kwl_client *client,
	uint32_t id,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	struct kwl_server *server;
	int error;
	int secret;

	/* A failed client is only waiting for cleanup and hears nothing further. */
	if (client->fatal)
		return;

	/* A client that stopped reading loses its connection rather than compositor memory. */
	error = kwl_emit(client, id, opcode, payload, size);
	if (error != 0) {
		kwl_client_fail(client);
		return;
	}

	/* The exit summary counts every queued seat event, those of a secret's typing left out. */
	server = client->server;
	secret = kwl_input_secret(server);
	if (!secret)
		server->seat_events++;

	/* Succeeded: the event is queued. */
	return;
}

/* Tells one pointer that it is over the focused surface, and where. */
static void
pointer_enter(
	struct kwl_object *pointer,
	struct kwl_object *surface,
	uint32_t serial)
{
	struct kwl_server *server;
	uint32_t words[4];

	/* Enter carries the serial, the surface and the surface-local position (the window's place taken off, the pointer's part between units added). */
	server = pointer->client->server;
	words[0] = serial;
	words[1] = surface->id;
	words[2] = (uint32_t)((server->pointer_x - surface->x) * 256 + server->pointer_fraction_x);
	words[3] = (uint32_t)((server->pointer_y - surface->y) * 256 + server->pointer_fraction_y);
	deliver(pointer->client, pointer->id, POINTER_ENTER, words, sizeof(words));

	/* Version 5 pointers see enter as a group of its own. */
	if (pointer->version >= POINTER_FRAME_VERSION)
		deliver(pointer->client, pointer->id, POINTER_FRAME, NULL, 0);

	/* Succeeded: the pointer is over the surface. */
	return;
}

/* Tells one keyboard that the focused surface has keyboard focus. */
static void
keyboard_enter(
	struct kwl_object *keyboard,
	struct kwl_object *surface,
	uint32_t serial)
{
	uint32_t words[3];

	/* Enter carries the serial, the surface and an empty array of held keys. */
	words[0] = serial;
	words[1] = surface->id;
	words[2] = 0;
	deliver(keyboard->client, keyboard->id, KEYBOARD_ENTER, words, sizeof(words));

	/* The modifier state that applies from now on follows enter. */
	serial = kwl_next_serial(keyboard->client->server);
	keyboard_modifiers(keyboard, serial);

	/* Succeeded: the keyboard is focused on the surface. */
	return;
}

/* Sends one keyboard the current depressed modifier mask. */
static void
keyboard_modifiers(
	struct kwl_object *keyboard,
	uint32_t serial)
{
	uint32_t words[5];

	/* The held modifiers and the locks (Caps Lock, Num Lock); nothing is latched and the group is 0. */
	words[0] = serial;
	words[1] = keyboard->client->server->modifiers;
	words[2] = 0;
	words[3] = keyboard->client->server->locked_modifiers;
	words[4] = 0;
	deliver(keyboard->client, keyboard->id, KEYBOARD_MODIFIERS, words, sizeof(words));

	/* Succeeded: the keyboard knows the modifier state. */
	return;
}

/*
 * Tells the surface the pointer was on that it left, when a motion was
 * the compositor's: its menus, App Home, Wiseview, the lock screen, the corners'
 * and the edges' gestures.  The client would otherwise keep the last place
 * it heard, and the item it lit there (BUG-141).  A window being moved,
 * resized, pulled or swiped, and a drag and drop, keep the pointer as before
 * (data.c has its own leave); the next motion that is the client's enters
 * again (kwl_seat_pointer_update).
 */
static void
motion_taken_leave(
	struct kwl_server *server)
{
	/* A window operation or a drag and drop keeps the pointer where it is. */
	if (server->drag != NULL ||
	    server->resize != NULL ||
	    server->pull != NULL ||
	    server->interactive_window != NULL ||
	    server->desktop_press ||
	    server->dnd_active)
		return;

	/* No surface has the pointer until a motion or a button is a client's again (kwl_seat_focus does not give it back). */
	server->pointer_taken = 1U;

	/* Nothing to leave. */
	if (server->pointer_surface == NULL)
		return;

	/* The surface hears leave. */
	kwl_seat_pointer_move(server, server->pointer_surface, NULL);
	server->pointer_surface = NULL;
}

/* Tells every keyboard of a surface's client that the focus left it (the pointer is kwl_seat_pointer_update's). */
static void
send_leave(
	struct kwl_object *surface)
{
	struct kwl_object *object;
	uint32_t words[2];

	/* Leave carries one serial and the surface. */
	words[0] = kwl_next_serial(surface->client->server);
	words[1] = surface->id;
	for (object = surface->client->objects; object != NULL; object = object->next) {
		/* Only live keyboards. */
		if (object->dead || object->kind != KWL_KEYBOARD)
			continue;

		/* The keyboard hears leave. */
		deliver(object->client, object->id, KEYBOARD_LEAVE, words, sizeof(words));
	}
}

/* Tells every keyboard of a surface's client that the focus arrived (the pointer is kwl_seat_pointer_update's). */
static void
send_enter(
	struct kwl_object *surface)
{
	struct kwl_object *object;
	uint32_t serial;

	/* One serial covers the enter on every keyboard of the client. */
	serial = kwl_next_serial(surface->client->server);
	for (object = surface->client->objects; object != NULL; object = object->next) {
		/* Only live keyboards. */
		if (object->dead || object->kind != KWL_KEYBOARD)
			continue;

		/* The keyboard hears enter, with the keys and modifiers held. */
		keyboard_enter(object, surface, serial);
	}
}

/* Prints which input objects one client currently holds. */
static void
report_seat(
	struct kwl_client *client)
{
	struct kwl_object *object;
	unsigned pointer;
	unsigned keyboard;
	unsigned touch;

	/* The client's live objects say whether it holds a pointer, a keyboard and a touch. */
	pointer = 0;
	keyboard = 0;
	touch = 0;
	for (object = client->objects; object != NULL; object = object->next) {
		/* Retired objects no longer count. */
		if (object->dead)
			continue;

		/* Record the three device kinds the log line reports. */
		if (object->kind == KWL_POINTER)
			pointer = 1;
		if (object->kind == KWL_KEYBOARD)
			keyboard = 1;
		if (object->kind == KWL_TOUCH)
			touch = 1;
	}

	/* One line per constructor keeps the test log short. */
	printf("KWL SEAT client=%llu pointer=%u keyboard=%u touch=%u\n", (unsigned long long)client->number, pointer, keyboard, touch);

	/* Succeeded: the line is printed. */
	return;
}

/* Sends a keyboard the no_keymap format with a descriptor of an empty file. */
static int
keyboard_keymap(
	struct kwl_object *keyboard)
{
	uint32_t words[2];
	uint32_t size;
	int descriptor;
	int error;
	int secret;

	/* The US XKB keymap (keymap.c, ws035-p078): a read-only descriptor of its file and its size. */
	words[0] = KEYMAP_XKB_V1;
	descriptor = kwl_keymap_descriptor(&size);
	words[1] = size;

	/* Without it the protocol still requires a descriptor: /dev/null is an empty file, and no keymap applies. */
	if (descriptor < 0) {
		descriptor = open("/dev/null", O_RDONLY | O_CLOEXEC);
		if (descriptor < 0)
			return errno;
		words[0] = KEYMAP_NO_KEYMAP;
		words[1] = 0;
	}

	/* The payload words are the format and the size; the descriptor travels beside them. */
	error = kwl_emit_fd(keyboard->client, keyboard->id, KEYBOARD_KEYMAP, words, sizeof(words), descriptor);
	if (error != 0)
		return error;

	/* The exit summary counts every queued seat event, those of a secret's typing left out. */
	secret = kwl_input_secret(keyboard->client->server);
	if (!secret)
		keyboard->client->server->seat_events++;

	/* Succeeded: the keyboard knows keys arrive as evdev codes. */
	return 0;
}

/*
 * Makes a surface the cursor, with its hotspot, or hides the cursor when
 * there is none.
 */
static void
set_cursor(
	struct kwl_server *server,
	struct kwl_client *client,
	struct kwl_object *surface,
	const unsigned char *bytes)
{
	int32_t hotspot[2];

	/* The previous cursor surface is an ordinary surface again. */
	if (server->cursor_surface != NULL && server->cursor_surface != surface)
		server->cursor_surface->cursor_role = 0;

	/* A cursor surface (or none) replaces a shape the client asked for; no surface hides the cursor. */
	server->dirty = 1;
	server->cursor_shape = 0;
	server->cursor_client = client;
	if (surface == NULL) {
		server->cursor_surface = NULL;
		server->cursor_hidden = 1;
		return;
	}

	/* The surface and the point of it that is the pointer's position. */
	memcpy(hotspot, bytes + 8, sizeof(hotspot));
	surface->cursor_role = 1;
	server->cursor_surface = surface;
	server->cursor_hotspot_x = hotspot[0];
	server->cursor_hotspot_y = hotspot[1];
	server->cursor_hidden = 0;
}

/* Sends one button directly to a live origin and returns its nonzero serial. */
static uint32_t
pointer_button(
    struct kwl_object *target,
    uint32_t time,
    uint32_t button,
    uint32_t state,
    unsigned complete)
{
	struct kwl_object *object;
	struct kwl_client *client;
	struct kwl_server *server;
	uint32_t words[4];

	/* Teardown or a failed connection has no live pointer destination. */
	if (target == NULL || target->dead)
		return 0U;

	/* The origin's client owns its pointer objects throughout this dispatch. */
	client = target->client;
	if (client->fatal)
		return 0U;

	/* The existing pointer protocol carries serial, time, physical button and state. */
	server = client->server;
	words[0] = kwl_next_serial(server);
	words[1] = time;
	words[2] = button;
	words[3] = state;
	for (object = client->objects; object != NULL; object = object->next) {
		/* Dead objects and interfaces other than wl_pointer receive no event. */
		if (object->kind != KWL_POINTER || object->dead)
			continue;

		/* Reuses the established buffered delivery and failure contract. */
		deliver(client, object->id, POINTER_BUTTON, words, sizeof(words));

		/* A direct release closes its origin's group even if ordinary focus moved. */
		if (complete && object->version >= POINTER_FRAME_VERSION)
			deliver(client, object->id, POINTER_FRAME, NULL, 0);
	}

	/* Succeeded: this event owns exactly one serial. */
	return words[0];
}

/* Retires borrowed client-operation identities before any later input delivery. */
static void
interactive_clear(
    struct kwl_server *server)
{
	/* The compositor owns these links, never the objects they borrow. */
	server->interactive_window = NULL;
	server->interactive_surface = NULL;
	server->interactive_button = 0U;

	/* No later release can reuse the retired destination. */
	return;
}
