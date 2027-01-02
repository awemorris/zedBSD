/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window keys in the compositor: takes the keys half.c names, finds the
 * window they are for and carries out what that window does.  A press taken
 * keeps its release, so the applications see neither.
 *
 * And the halves of the screen: putting a window in one, giving it its size
 * back when it is dragged out, and the frame and the drop of a window dragged
 * to a side of the screen.
 */

#include "kwl.h"
#include "desktop.h"
#include "extras.h"
#include "half.h"
#include "toplevel.h"

#include <stddef.h>
#include <stdio.h>

/* How far a window in a half is dragged by its title before it takes its size back (pixels). */
#define HALF_LIFT		8

/* How far a window must have moved from where its drag began to go to a half when let go at a side (pixels). */
#define HALF_DRAG		16

/* The evdev codes of the keys the window keys may take, each with its bit in half_keys_eaten. */
#define HALF_EATEN_F4		62U
#define HALF_EATEN_UP		103U
#define HALF_EATEN_LEFT		105U
#define HALF_EATEN_RIGHT	106U
#define HALF_EATEN_DOWN		108U
#define HALF_EATEN_DELETE	111U

/*
 * The presses taken whose releases are still to come, one bit of
 * half_key_bit each; 0 while none is held.  Only the compositor's input
 * path touches it.
 */
static uint32_t half_keys_eaten;

static uint32_t half_key_bit(uint32_t key);
static void half_close(struct kwl_server *server);
static void half_arrow(struct kwl_server *server, unsigned asked);
static unsigned half_wanted(struct kwl_server *server, struct kwl_object *surface);
static int half_fixed(const struct kwl_object *surface);
static int half_frame_of(struct kwl_server *server, const struct kwl_object *surface, unsigned side, unsigned slot, struct kwl_arrange_rect *frame, int32_t *title);
static void half_replace(struct kwl_server *server, struct kwl_object *surface);
static void half_beside(struct kwl_server *server, struct kwl_object *surface, int direction, unsigned side);
static void half_limits(const struct kwl_object *surface, int32_t limits[4]);
static void half_keep_place(struct kwl_server *server, const struct kwl_object *surface, int32_t *x, int32_t *y, uint32_t *width, uint32_t *height);

/*
 * Takes a key of the window shortcuts.  Returns 1 when the key is theirs
 * (the press, its repeats and its release), 0 when it goes on.
 */
int
kwl_half_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	uint32_t bit;
	uint32_t eaten;
	unsigned asked;
	int swapping;
	int switching;

	/* Only the keys a shortcut may use. */
	bit = half_key_bit(key);
	if (bit == 0U)
		return 0;

	/* The release of a press taken goes no further, whatever is held by then. */
	eaten = half_keys_eaten & bit;
	if (state == 0U) {
		if (eaten == 0U)
			return 0;
		half_keys_eaten &= ~bit;
		return 1;
	}

	/* A key held on repeats for nothing. */
	if (state == 2U) {
		if (eaten == 0U)
			return 0;
		return 1;
	}

	/* A press with the modifiers of a shortcut. */
	asked = kwl_half_shortcut(key, server->modifiers);
	if (asked == KWL_HALF_KEY_NONE)
		return 0;
	half_keys_eaten |= bit;

	/* Nothing moves while a window is dragged, resized or swapped, or the switcher's list shows. */
	swapping = kwl_arrange_swapping();
	switching = kwl_switch_on(server);
	if (server->drag != NULL || server->pull != NULL || server->resize != NULL || swapping || switching) {
		printf("KWL HALF busy\n");
		return 1;
	}

	/* Close asks the window with the keyboard; the rest ask the one in front. */
	if (asked == KWL_HALF_KEY_CLOSE)
		half_close(server);
	else
		half_arrow(server, asked);

	/* Succeeded: the key was the compositor's, whether a window moved or not. */
	return 1;
}

/*
 * Places a window in the left or right half of the output in `slot`, keeping
 * the place and size it had before the first half, and slides it there when
 * the output is its own.  A maximized window's docked mode ends first.
 * Returns 1 when placed, 0 (nothing changed) when the window fits nowhere.
 */
int
kwl_half_place(
	struct kwl_server *server,
	struct kwl_object *surface,
	unsigned side,
	unsigned slot,
	const char *via)
{
	struct kwl_arrange_rect frame;
	struct kwl_plane_rect outputs[KWL_PLANE_SLOTS];
	int32_t from[4];
	int32_t keep_x;
	int32_t keep_y;
	uint32_t keep_width;
	uint32_t keep_height;
	int32_t title;
	unsigned count;
	unsigned current;
	int crosses;
	int fits;

	/* One window at a time, always docked (--single): none goes into a half. */
	if (server->single) {
		printf("KWL HALF none surface=%u why=single\n", surface->id);
		return 0;
	}

	/* The frame of the half in the work area of that output. */
	fits = half_frame_of(server, surface, side, slot, &frame, &title);
	if (!fits) {
		printf("KWL HALF none surface=%u why=size\n", surface->id);
		return 0;
	}

	/* Where the body is drawn now, for the slide. */
	kwl_glass_body(server, surface, from);
	crosses = 0;
	if (slot != surface->output)
		crosses = 1;

	/* The docked mode ends, so that the windows it hid come back. */
	kwl_glass_leave_quiet(server, surface->output, "half");
	if (crosses)
		kwl_glass_leave_quiet(server, slot, "half");

	/* The place to go back to, read after the mode ended. */
	half_keep_place(server, surface, &keep_x, &keep_y, &keep_width, &keep_height);

	/* To another output, the place to go back to is carried with the window. */
	if (crosses) {
		count = kwl_outputs(server, outputs);
		current = surface->output;
		if (current >= count || outputs[current].width == 0U)
			current = KWL_PLANE_ANCHOR;
		kwl_plane_carry(&outputs[current], &outputs[slot], keep_x, keep_y, keep_width, keep_height, kwl_output_top(server, slot), &keep_x, &keep_y);
		kwl_window_to_output(server, surface, slot, via);
	}

	/* The window there, and then its half (placing a window forgets it). */
	kwl_glass_place_body(server, surface, frame.x, frame.y + title, frame.width, frame.height - title);
	surface->half = side;
	surface->half_x = keep_x;
	surface->half_y = keep_y;
	surface->half_width = keep_width;
	surface->half_height = keep_height;

	/* It slides on its own output only: another one draws it at once. */
	if (!crosses)
		kwl_glass_glide(server, surface, from);

	/* The log names where it went. */
	printf("KWL HALF place surface=%u side=%u output=%u x=%d y=%d w=%d h=%d via=%s\n", surface->id, side, slot, frame.x, frame.y + title, frame.width, frame.height - title, via);

	/* Succeeded: the window is in the half. */
	return 1;
}

/*
 * While a window in a half is dragged by its title, holds it where it is
 * until the pointer has gone HALF_LIFT pixels, then gives it the size it had
 * before the half, under the pointer.  Returns 1 while it holds the window.
 */
int
kwl_half_drag(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	int32_t along;
	int32_t down;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;

	/* Only a window in a half. */
	if (surface->half == KWL_HALF_NONE)
		return 0;

	/* A press moved a little is a press, not a drag. */
	along = server->pointer_x - (server->drag_start_x + server->drag_dx);
	down = server->pointer_y - (server->drag_start_y + server->drag_dy);
	if (along > -HALF_LIFT && along < HALF_LIFT && down > -HALF_LIFT && down < HALF_LIFT)
		return 1;

	/* The size and place it had, taken before placing it forgets them. */
	x = surface->half_x;
	y = surface->half_y;
	width = surface->half_width;
	height = surface->half_height;

	/* The pointer keeps its share of the title's width, and a release in the bar comes back to the old place. */
	if (surface->window_width != 0U)
		server->drag_dx = (int32_t)((int64_t)server->drag_dx * width / surface->window_width);
	server->drag_start_x = x;
	server->drag_start_y = y;

	/* Under the pointer at its own size. */
	kwl_glass_place_body(server, surface, server->pointer_x - server->drag_dx, server->pointer_y - server->drag_dy, (int32_t)width, (int32_t)height);
	printf("KWL HALF lift surface=%u w=%u h=%u\n", surface->id, width, height);

	/* Succeeded: the move goes on from here. */
	return 0;
}

/*
 * Puts every window in a half of the output in `slot` into the same half of
 * the output's new work area, minimized ones too; a fullscreen one keeps the
 * new place for when it is a window again.
 */
void
kwl_half_output_resized(
	struct kwl_server *server,
	unsigned slot)
{
	struct kwl_client *client;
	struct kwl_object *surface;

	/* Each live window of every client that is in a half of this output. */
	for (client = server->clients; client != NULL; client = client->next) {
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind != KWL_SURFACE || surface->dead || !surface->mapped)
				continue;
			if (surface->role == NULL || surface->role->top == NULL)
				continue;
			if (surface->output != slot || surface->half == KWL_HALF_NONE || surface->maximized)
				continue;

			/* Its half of the new work area. */
			half_replace(server, surface);
		}
	}
}

/*
 * Follows the pointer of a dragged window: which half it would go to if let
 * go now, shown as a frame (kwl_half_hint) and told in the log when it
 * changes.
 */
void
kwl_half_follow(
	struct kwl_server *server)
{
	struct kwl_object *surface;
	unsigned side;

	/* No move, no half. */
	surface = server->drag;
	side = KWL_HALF_NONE;
	if (surface != NULL)
		side = half_wanted(server, surface);
	if (side == server->half_hint)
		return;

	/* The frame comes or goes: the output is drawn whole. */
	server->half_hint = side;
	server->dirty = 1;
	if (surface == NULL)
		return;
	printf("KWL HALF hint surface=%u side=%u\n", surface->id, side);
}

/*
 * Puts a window let go at a side of its output in that half, remembering the
 * place and size it had before the drag.  Returns 1 when it did.
 */
int
kwl_half_release(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	int32_t from[4];
	int32_t x;
	int32_t y;
	int32_t along;
	int32_t down;
	unsigned side;
	unsigned start;
	int placed;

	/* The frame goes with the drag. */
	if (server->half_hint != KWL_HALF_NONE) {
		server->half_hint = KWL_HALF_NONE;
		server->dirty = 1;
	}

	/* The pointer says where it was let go: not what an earlier motion said. */
	side = half_wanted(server, surface);
	if (side == KWL_HALF_NONE)
		return 0;

	/* A press that hardly moved is a click. */
	along = surface->x - server->drag_start_x;
	down = surface->y - server->drag_start_y;
	if (along > -HALF_DRAG && along < HALF_DRAG && down > -HALF_DRAG && down < HALF_DRAG)
		return 0;

	/* Where it is now, for the slide; and the place before the drag, to go back to (unless it began on another output). */
	kwl_glass_body(server, surface, from);
	x = surface->x;
	y = surface->y;
	start = kwl_output_at(server, server->drag_start_x, server->drag_start_y);
	if (start == surface->output) {
		surface->x = server->drag_start_x;
		surface->y = server->drag_start_y;
	}

	/* Into the half; the window stays where it was let go when it fits nowhere. */
	placed = kwl_half_place(server, surface, side, surface->output, "drag");
	if (!placed) {
		surface->x = x;
		surface->y = y;
		return 0;
	}

	/* Succeeded: it slides from where it was let go. */
	kwl_glass_glide(server, surface, from);
	return 1;
}

/*
 * Gives the frame of the half the dragged window would go to, for the output
 * drawn now.  Returns 0 when there is none to show on it.
 */
int
kwl_half_hint(
	struct kwl_server *server,
	struct kwl_arrange_rect *frame)
{
	struct kwl_object *surface;
	int32_t title;
	int fits;

	/* Only a move with a half under it, on the output the window is on. */
	surface = server->drag;
	if (surface == NULL || server->half_hint == KWL_HALF_NONE || surface->output != server->view_output)
		return 0;

	/* The frame it would take. */
	fits = half_frame_of(server, surface, server->half_hint, surface->output, frame, &title);
	if (!fits)
		return 0;

	/* Succeeded: the frame to show. */
	return 1;
}

/* Tells the bit a key has in half_keys_eaten; 0 for a key no shortcut uses. */
static uint32_t
half_key_bit(
	uint32_t key)
{
	/* One bit for each key. */
	switch (key) {
	case HALF_EATEN_UP:
		return 1U;
	case HALF_EATEN_DOWN:
		return 2U;
	case HALF_EATEN_DELETE:
		return 4U;
	case HALF_EATEN_F4:
		return 8U;
	case HALF_EATEN_LEFT:
		return 16U;
	case HALF_EATEN_RIGHT:
		return 32U;
	default:
		break;
	}

	/* Succeeded: a key of no shortcut. */
	return 0U;
}

/* Asks the window with the keyboard to close, as its close button does. */
static void
half_close(
	struct kwl_server *server)
{
	struct kwl_object *surface;
	int desktop_surface;

	/* The window with the keyboard. */
	surface = server->focus;
	if (surface == NULL || surface->dead || !surface->mapped) {
		printf("KWL HALF close none\n");
		return;
	}

	/* A window of its own that can be asked, and not the desktop's icons. */
	desktop_surface = kwl_desktop_is(surface);
	if (surface->role == NULL ||
	    surface->role->top == NULL ||
	    surface->role->top->kind != KWL_TOPLEVEL ||
	    desktop_surface) {
		printf("KWL HALF close none\n");
		return;
	}

	/* The application asks to save what it must; a silent one is offered to be ended. */
	kwl_toplevel_close_ask(surface);
	printf("KWL HALF close surface=%u client=%llu\n", surface->id, (unsigned long long)surface->client->number);
}

/* Moves the window in front (a sheet's parent for a sheet) as an arrow asks. */
static void
half_arrow(
	struct kwl_server *server,
	unsigned asked)
{
	struct kwl_half_window window;
	struct kwl_object *surface;
	struct kwl_object *parent;
	const char *name;
	unsigned action;
	int desktop_surface;
	int fixed;

	/* The keyboard on the desktop's icons moves no window. */
	desktop_surface = 0;
	if (server->focus != NULL)
		desktop_surface = kwl_desktop_is(server->focus);
	if (desktop_surface) {
		printf("KWL HALF none why=desktop\n");
		return;
	}

	/* The window in front, its parent for a sheet. */
	surface = kwl_top_window(server);
	if (surface != NULL) {
		parent = kwl_sheet_parent(surface);
		if (parent != NULL)
			surface = parent;
	}

	/* No window shows. */
	if (surface == NULL) {
		printf("KWL HALF none why=no-window\n");
		return;
	}

	/* What the window is, and so what it does. */
	window.maximized = 0U;
	if (surface->maximized)
		window.maximized = 1U;
	window.fullscreen = 0U;
	if (surface->fullscreen)
		window.fullscreen = 1U;
	window.child = 0U;
	if (surface->parent_window != NULL)
		window.child = 1U;
	window.fixed = 0U;
	fixed = half_fixed(surface);
	if (fixed)
		window.fixed = 1U;
	window.half = surface->half;
	action = kwl_half_action(&window, asked);
	name = "down";
	if (asked == KWL_HALF_KEY_UP)
		name = "up";
	else if (asked == KWL_HALF_KEY_LEFT)
		name = "left";
	else if (asked == KWL_HALF_KEY_RIGHT)
		name = "right";
	printf("KWL HALF asked=%s action=%u surface=%u client=%llu\n", name, action, surface->id, (unsigned long long)surface->client->number);

	/* Does it, as the window's buttons do. */
	switch (action) {
	case KWL_HALF_MAXIMIZE:
		kwl_glass_dock_window(server, surface, "key");
		break;
	case KWL_HALF_FLOAT:
		kwl_glass_toplevel_request(server, surface, KWL_TOPLEVEL_UNMAXIMIZE);
		break;
	case KWL_HALF_MINIMIZE:
		kwl_glass_toplevel_request(server, surface, KWL_TOPLEVEL_MINIMIZE);
		break;
	case KWL_HALF_TO_LEFT:
		(void)kwl_half_place(server, surface, KWL_HALF_LEFT, surface->output, "key");
		break;
	case KWL_HALF_TO_RIGHT:
		(void)kwl_half_place(server, surface, KWL_HALF_RIGHT, surface->output, "key");
		break;
	case KWL_HALF_BESIDE_LEFT:
		half_beside(server, surface, -1, KWL_HALF_RIGHT);
		break;
	case KWL_HALF_BESIDE_RIGHT:
		half_beside(server, surface, 1, KWL_HALF_LEFT);
		break;
	default:
		break;
	}
}

/*
 * Tells which half the dragged window would go to with the pointer where it
 * is: a side of the window's output, when it can be in a half there.
 */
static unsigned
half_wanted(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	struct kwl_plane_rect outputs[KWL_PLANE_SLOTS];
	struct kwl_arrange_rect frame;
	int32_t title;
	unsigned count;
	unsigned side;
	int fixed;
	int fits;

	/* The pointer on the window's output, at a side of it. */
	if (surface->output != server->pointer_output)
		return KWL_HALF_NONE;
	count = kwl_outputs(server, outputs);
	side = kwl_half_edge(outputs, count, surface->output, KWL_GLASS_BAR, server->pointer_x, server->pointer_y);
	if (side == KWL_HALF_NONE)
		return KWL_HALF_NONE;

	/* A dialog, and a window of one size, stay where they are. */
	if (surface->parent_window != NULL)
		return KWL_HALF_NONE;
	fixed = half_fixed(surface);
	if (fixed)
		return KWL_HALF_NONE;

	/* And one that fits no half. */
	fits = half_frame_of(server, surface, side, surface->output, &frame, &title);
	if (!fits)
		return KWL_HALF_NONE;

	/* Succeeded: that half. */
	return side;
}

/* Tells whether a window is of one size: its smallest and largest are the same. */
static int
half_fixed(
	const struct kwl_object *surface)
{
	/* The client gives no size to choose from. */
	if (surface->min_width > 0 &&
	    surface->min_width == surface->max_width &&
	    surface->min_height == surface->max_height)
		return 1;

	/* Succeeded: it takes other sizes. */
	return 0;
}

/*
 * Gives a window's frame in a half of the work area of the output in `slot`,
 * and the height of its title bar above the body.  Returns 0 when it fits
 * nowhere.
 */
static int
half_frame_of(
	struct kwl_server *server,
	const struct kwl_object *surface,
	unsigned side,
	unsigned slot,
	struct kwl_arrange_rect *frame,
	int32_t *title)
{
	struct kwl_arrange_rect area;
	int32_t limits[4];
	int decorated;
	int fits;

	/* The window's sizes and the title bar the compositor gives it. */
	half_limits(surface, limits);
	*title = 0;
	decorated = kwl_decoration_server(surface);
	if (decorated)
		*title = KWL_GLASS_TITLE + KWL_GLASS_GAP;

	/* The half in that output's work area. */
	kwl_glass_work_area(server, slot, &area);
	fits = kwl_half_frame(&area, side, *title, limits, frame);
	if (!fits)
		return 0;

	/* Succeeded: the frame. */
	return 1;
}

/* Places a window in a half again, in the work area its output has now. */
static void
half_replace(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	struct kwl_arrange_rect frame;
	int32_t keep_x;
	int32_t keep_y;
	uint32_t keep_width;
	uint32_t keep_height;
	int32_t title;
	unsigned side;
	int fits;

	/* The half it is in, and what it remembers, taken before placing it forgets them. */
	side = surface->half;
	keep_x = surface->half_x;
	keep_y = surface->half_y;
	keep_width = surface->half_width;
	keep_height = surface->half_height;

	/* The frame of that half in the new work area; a window that fits nowhere is no longer in a half. */
	fits = half_frame_of(server, surface, side, surface->output, &frame, &title);
	if (!fits) {
		surface->half = KWL_HALF_NONE;
		return;
	}

	/* A fullscreen window is told nothing now: it comes back to these. */
	if (surface->fullscreen) {
		surface->window_x = frame.x;
		surface->window_y = frame.y + title;
		surface->window_width = (uint32_t)frame.width;
		surface->window_height = (uint32_t)(frame.height - title);
		return;
	}

	/* The window there, and then its half again. */
	kwl_glass_place_body(server, surface, frame.x, frame.y + title, frame.width, frame.height - title);
	surface->half = side;
	surface->half_x = keep_x;
	surface->half_y = keep_y;
	surface->half_width = keep_width;
	surface->half_height = keep_height;
}

/*
 * Takes a window past the outer edge of its half: to the far half of the
 * display beside it that way, when there is one.
 */
static void
half_beside(
	struct kwl_server *server,
	struct kwl_object *surface,
	int direction,
	unsigned side)
{
	struct kwl_plane_rect outputs[KWL_PLANE_SLOTS];
	unsigned count;
	int target;

	/* The display beside, if there is one that way. */
	count = kwl_outputs(server, outputs);
	target = kwl_plane_neighbour(outputs, count, surface->output, direction);
	if (target < 0) {
		printf("KWL HALF none why=edge\n");
		return;
	}

	/* Succeeded: the half of it on the side the window came from. */
	(void)kwl_half_place(server, surface, side, (unsigned)target, "key");
}

/* Gives a window's smallest width and height and its largest ones, as kwl_half_frame reads them. */
static void
half_limits(
	const struct kwl_object *surface,
	int32_t limits[4])
{
	/* The client's own sizes; 0 is no limit. */
	limits[0] = surface->min_width;
	limits[1] = surface->min_height;
	limits[2] = surface->max_width;
	limits[3] = surface->max_height;
}

/*
 * Gives the place and size a window goes back to from a half: those it had
 * before its first half, so that going from half to half keeps them.
 */
static void
half_keep_place(
	struct kwl_server *server,
	const struct kwl_object *surface,
	int32_t *x,
	int32_t *y,
	uint32_t *width,
	uint32_t *height)
{
	/* Already in a half: what it remembers. */
	if (surface->half != KWL_HALF_NONE) {
		*x = surface->half_x;
		*y = surface->half_y;
		*width = surface->half_width;
		*height = surface->half_height;
		return;
	}

	/* Succeeded: where it is, at the size it has. */
	*x = surface->x;
	*y = surface->y;
	kwl_glass_settled_size(server, surface, width, height);
}
