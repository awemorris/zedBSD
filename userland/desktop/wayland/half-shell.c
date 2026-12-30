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
 */

#include "kwl.h"
#include "desktop.h"
#include "half.h"
#include "toplevel.h"

#include <stddef.h>
#include <stdio.h>

/* The evdev codes of the keys the window keys may take, each with its bit in half_keys_eaten. */
#define HALF_EATEN_F4		62U
#define HALF_EATEN_UP		103U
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
	action = kwl_half_action(&window, asked);
	name = "down";
	if (asked == KWL_HALF_KEY_UP)
		name = "up";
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
	default:
		break;
	}
}
