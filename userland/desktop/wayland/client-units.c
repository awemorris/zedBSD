/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The units of a window: what one step of a size or a place means to its
 * client.  The compositor's own coordinates are the plane's logical units
 * everywhere; a client's units are the same, but for one case.  A game's
 * window, while it is fullscreen, takes the display's pixels as its units:
 * it is told the display's own size and a scale of one, so it draws an
 * image that goes to the display without composing, as on a display at
 * 100 %.  Its popups and sub-surfaces have the same units as it.
 *
 * A change of units moves in steps, so that an image is never read in the
 * units it was not drawn in: the compositor sends a configure that tells
 * the units, the client acknowledges it, the client commits an image drawn
 * after that, and the image is taken to be shown.  Only then are the units
 * of the window the new ones.
 *
 * A value sent to a client goes through kwl_units_to_client, and a value a
 * client gave goes through kwl_units_from_client.
 */

#include "kwl.h"
#include "extras.h"
#include "scale.h"
#include "scanout-rules.h"

#include <stdio.h>
#include <string.h>

/* How far up a surface's parents the window is looked for. */
#define UNITS_DEPTH	16U

static const struct kwl_object *units_window(const struct kwl_object *surface);
static unsigned units_scale(const struct kwl_object *surface);
static unsigned units_last(const struct kwl_object *surface);

/*
 * Answers whether a surface's window should be told the display's pixels as its units.
 *
 * It is so for a fullscreen window of the game content type on the anchor
 * display.  A sub-surface or a popup answers as its window does.
 */
unsigned
kwl_units_wanted(
	const struct kwl_object *surface)
{
	const struct kwl_object *window;

	/* A surface that belongs to no window keeps the logical units. */
	window = units_window(surface);
	if (window == NULL)
		return 0U;

	/* Only a fullscreen window takes the display's pixels. */
	if (window->fullscreen == 0U)
		return 0U;

	/* Only a game's window does; a video's is scaled as every other. */
	if (window->content_type != KWL_SCANOUT_CONTENT_GAME)
		return 0U;

	/* A fullscreen window is on the anchor display, whose pixels these are. */
	if (window->output != KWL_PLANE_ANCHOR)
		return 0U;

	/* Succeeded: the window takes the display's pixels. */
	return 1U;
}

/*
 * Turns a value of the compositor's logical units into the units of a surface's client.
 *
 * The value may be a place in 24.8 fixed point; the fraction is scaled
 * with it.  It is rounded to the nearest, a half away from zero.
 */
int32_t
kwl_units_to_client(
	const struct kwl_object *surface,
	int32_t value)
{
	unsigned scale;
	int64_t magnitude;
	int64_t scaled;

	/* The logical units are the client's own where the scale is one. */
	scale = units_scale(surface);
	if (scale == KWL_SCALE_ONE)
		return value;

	/* Scales the magnitude with the half added, so that both signs round alike. */
	magnitude = value;
	if (magnitude < 0)
		magnitude = -magnitude;
	scaled = (magnitude * (int64_t)scale + (int64_t)(KWL_SCALE_ONE / 2U)) / (int64_t)KWL_SCALE_ONE;
	if (value < 0)
		scaled = -scaled;

	/* Succeeded: the value in the client's units. */
	return (int32_t)scaled;
}

/*
 * Turns a value a surface's client gave into the compositor's logical units.
 *
 * A length of some pixels keeps at least one unit.
 */
int32_t
kwl_units_from_client(
	const struct kwl_object *surface,
	int32_t value)
{
	unsigned scale;
	int64_t magnitude;
	int64_t logical;

	/* The client's units are the logical ones where the scale is one. */
	scale = units_scale(surface);
	if (scale == KWL_SCALE_ONE)
		return value;

	/* Divides the magnitude by the display's scale and gives the sign back. */
	magnitude = value;
	if (magnitude < 0)
		magnitude = -magnitude;
	logical = (int64_t)kwl_scale_logical((uint32_t)magnitude, scale);
	if (value < 0)
		logical = -logical;

	/* Succeeded: the value in the logical units. */
	return (int32_t)logical;
}

/*
 * Notes the units a configure just sent to a window told it.
 *
 * Only a configure that changes the units is kept, until the client
 * acknowledges it.  When the list is full the oldest is given up.
 */
void
kwl_units_configured(
	struct kwl_object *surface,
	uint32_t serial)
{
	unsigned pixels;
	unsigned last;

	/* A configure of the same units as the one before changes nothing. */
	pixels = kwl_units_wanted(surface);
	last = units_last(surface);
	if (pixels == last)
		return;

	/* Gives up the oldest entry when the client left them all unacknowledged. */
	if (surface->units_told_count == KWL_UNITS_TOLD) {
		memmove(&surface->units_told[0], &surface->units_told[1], (KWL_UNITS_TOLD - 1U) * sizeof(surface->units_told[0]));
		surface->units_told_count--;
	}

	/* Keeps the serial and the units it told. */
	surface->units_told[surface->units_told_count].serial = serial;
	surface->units_told[surface->units_told_count].pixels = pixels;
	surface->units_told_count++;
}

/*
 * Takes up the units of the configures a client acknowledged.
 *
 * The commits after this are in the units of the newest configure up to
 * the serial.
 */
void
kwl_units_acknowledged(
	struct kwl_object *surface,
	uint32_t serial)
{
	/* Takes the entries up to the serial, oldest first. */
	while (surface->units_told_count != 0U && surface->units_told[0].serial <= serial) {
		surface->units_acked = surface->units_told[0].pixels;
		surface->units_told_count--;
		memmove(&surface->units_told[0], &surface->units_told[1], surface->units_told_count * sizeof(surface->units_told[0]));
	}
}

/*
 * Answers whether a window's units differ from those it was last told.
 *
 * On a display at 100 % both units are the same, and the answer is no.
 */
unsigned
kwl_units_stale(
	const struct kwl_object *surface)
{
	unsigned scale;
	unsigned wanted;
	unsigned last;

	/* Nothing is to tell where the scale is one or not known yet. */
	scale = surface->client->server->scale120;
	if (scale == 0U || scale == KWL_SCALE_ONE)
		return 0U;

	/* Compares the units wanted now with those told last. */
	wanted = kwl_units_wanted(surface);
	last = units_last(surface);
	if (wanted != last)
		return 1U;

	/* Succeeded: the window knows its units. */
	return 0U;
}

/*
 * Notes the units of the image a surface's commit queued.
 */
void
kwl_units_committed(
	struct kwl_object *surface)
{
	/* The commit is drawn in the units acknowledged before it. */
	surface->units_queued = surface->units_acked;
}

/*
 * Takes up the units of the image a surface shows from now.
 */
void
kwl_units_adopted(
	struct kwl_object *surface)
{
	struct kwl_server *server;

	/* The units change only where the image was drawn in other units. */
	if (surface->units_pixels == surface->units_queued)
		return;

	/* The surface's size on the output changes with them, so the screen is drawn again. */
	server = surface->client->server;
	surface->units_pixels = surface->units_queued;
	server->dirty = 1;
	printf("KWL UNITS surface=%u pixels=%u scale=%u client=%llu\n", surface->id, surface->units_pixels, server->scale120, (unsigned long long)surface->client->number);
}

/* Finds the toplevel window a surface belongs to, or NULL. */
static const struct kwl_object *
units_window(
	const struct kwl_object *surface)
{
	unsigned depth;

	/* Climbs from a sub-surface and a popup to the window that holds them. */
	for (depth = 0U; depth < UNITS_DEPTH; depth++) {
		/* A surface that is gone belongs to no window. */
		if (surface == NULL)
			return NULL;

		/* A sub-surface goes with its parent. */
		if (surface->sub_parent != NULL) {
			surface = surface->sub_parent;
		} else if (surface->role != NULL &&
			   surface->role->top != NULL &&
			   surface->role->top->kind == KWL_POPUP) {
			/* A popup goes with the surface it is placed on. */
			surface = surface->role->top->popup_parent;
		} else if (surface->role != NULL &&
			   surface->role->top != NULL &&
			   surface->role->top->kind == KWL_TOPLEVEL) {
			return surface;
		} else {
			return NULL;
		}
	}

	/* A chain that long is taken to have no window. */
	return NULL;
}

/* Answers the scale between the logical units and a surface's client's units. */
static unsigned
units_scale(
	const struct kwl_object *surface)
{
	const struct kwl_object *window;
	unsigned scale;

	/* A surface of no window, or of one in logical units, has the scale one. */
	window = units_window(surface);
	if (window == NULL || window->units_pixels == 0U)
		return KWL_SCALE_ONE;

	/* A display whose scale is not known yet counts as 100 %. */
	scale = window->client->server->scale120;
	if (scale == 0U)
		return KWL_SCALE_ONE;

	/* Succeeded: the display's scale, which the window's pixels are by. */
	return scale;
}

/* Answers whether a window was last told the display's pixels. */
static unsigned
units_last(
	const struct kwl_object *surface)
{
	/* A configure not acknowledged yet is newer than the one acknowledged. */
	if (surface->units_told_count != 0U)
		return surface->units_told[surface->units_told_count - 1U].pixels;

	/* Succeeded: what the client acknowledged. */
	return surface->units_acked;
}
