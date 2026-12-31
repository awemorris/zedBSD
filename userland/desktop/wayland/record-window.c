/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recording of one window.
 *
 * A window's picture is not cut out of the desktop's: the windows and
 * notifications over it would be in it.  It is drawn again, into an image of
 * the window's own size (its logical size at its display's scale, rounded
 * down to even pixels): the body without the title bar, shadow and rounded
 * corners, on a plain background for a see-through one, with its
 * sub-surfaces, its sheets (and theirs) and popups where they lie inside it,
 * and the cursor while the pointer is over it.  The frame's blit into the
 * recorder's grab then takes that image as it takes the desktop's picture.  A
 * window hidden, minimized or on another desktop is drawn the same way.
 *
 * The pointer's place may tell what is typed with it (the keys of a dialog's
 * keypad or of the on-screen keyboard), and none of those are in this
 * picture.  So the cursor is taken only while the window has the pointer:
 * not over the compositor's screens, menus and dialogs, nor while the
 * pointer's place is one the log keeps quiet about (input-secret.c).  A drag
 * of another client shows as the compositor's arrow alone, without its icon.
 */

#include "record-window.h"

#include "compose.h"
#include "extras.h"
#include "glass.h"
#include "kwl.h"
#include "menu.h"
#include "notify-view.h"
#include "popup.h"
#include "record.h"
#include "scale.h"
#include "subsurface.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The most popups and sheets one window's picture draws. */
#define WINDOW_POPUPS	16U
#define WINDOW_SHEETS	8U

/* The most sheets hung one under another that lead to their window. */
#define WINDOW_NESTED	8U

/* The longest side of a window's picture: what the recorder takes (the GPU's largest image may be less). */
#define WINDOW_SIDE_MOST	16384U

/* The most levels of sub-surfaces the picture's mark follows (subsurface.c's own limit). */
#define WINDOW_DEPTH	16U

/* The mark's start and step (FNV-1a, 64 bits). */
#define MARK_START	0xcbf29ce484222325ULL
#define MARK_PRIME	0x00000100000001b3ULL

/* What a window's picture takes of the pointer. */
#define WINDOW_POINTER_NONE	0U	/* nothing: it is not the window's, or its place tells a secret */
#define WINDOW_POINTER_CURSOR	1U	/* the cursor and a drag's icon, as the frame draws them */
#define WINDOW_POINTER_ARROW	2U	/* the compositor's arrow alone, over another client's drag */

/* The kept window and its picture. */
static struct {
	struct kwl_object *window;
	VkDevice device;
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
	VkFramebuffer framebuffer;
	VkRenderPass pass;
	VkExtent2D extent;		/* the picture's pixels */
	VkExtent2D size;		/* the window's units when it was made */
} record_window;

static int window_selectable(const struct kwl_server *server, const struct kwl_object *surface);
static struct kwl_object *window_sheet_root(struct kwl_object *surface);
static struct kwl_object *window_plain_at(struct kwl_server *server, int32_t x, int32_t y);
static void window_origin(struct kwl_server *server, struct kwl_object *surface, int32_t *x, int32_t *y);
static unsigned window_scale(const struct kwl_server *server, struct kwl_object *window);
static unsigned window_sheets(const struct kwl_server *server, const struct kwl_object *window, struct kwl_object **sheets);
static unsigned window_popups(struct kwl_server *server, const struct kwl_object *window, struct kwl_object **popups);
static void window_draw_surface(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, int32_t x, int32_t y);
static int window_covered(struct kwl_server *server);
static unsigned window_pointer(struct kwl_server *server, const struct kwl_object *window);
static void window_draw_parts(struct kwl_server *server, struct kwl_list *command, struct kwl_object *window);
static uint64_t mark_word(uint64_t mark, uint64_t word);
static uint64_t mark_surface(uint64_t mark, const struct kwl_object *surface, int32_t x, int32_t y, unsigned depth);
static uint64_t mark_pointer(struct kwl_server *server, uint64_t mark, const struct kwl_object *window, const VkRect2D *rect);
static void window_pass(struct kwl_server *server, struct kwl_list *command, struct kwl_object *window, const VkRect2D *rect);
static VkResult window_make_pass(struct kwl_compose *compose);
static VkResult window_make_image(struct kwl_compose *compose, const VkExtent2D *extent);

/*
 * Keeps the window chosen on the panel, or forgets it (NULL).
 */
void
kwl_record_window_keep(
	struct kwl_object *window)
{
	record_window.window = window;
}

/*
 * Gives the window chosen or recorded.
 */
struct kwl_object *
kwl_record_window_shown(void)
{
	/* Succeeded: the window, or NULL. */
	return record_window.window;
}

/*
 * Finds the window that may be chosen at a point: a window of the desktop
 * shown that is not minimized; a sheet or a popup over it is its window's.
 */
struct kwl_object *
kwl_record_window_at(
	struct kwl_server *server,
	int32_t x,
	int32_t y)
{
	struct kwl_object *popups[WINDOW_POPUPS];
	struct kwl_object *found;
	uint32_t width;
	uint32_t height;
	unsigned count;
	unsigned index;
	int32_t left;
	int32_t top;
	int shown;
	int selectable;

	/* The popups lie over every window, the last made topmost. */
	found = NULL;
	count = kwl_popup_collect(server, popups, WINDOW_POPUPS);
	for (index = count; index > 0U && found == NULL; index--) {
		shown = kwl_popup_origin(server, popups[index - 1U], &left, &top);
		if (shown != 0)
			continue;

		/* Where the popup lies. */
		kwl_surface_size(popups[index - 1U], &width, &height);
		if (x < left ||
		    y < top ||
		    x >= left + (int32_t)width ||
		    y >= top + (int32_t)height)
			continue;

		/* A popup without a window is over every window there. */
		found = kwl_popup_root(popups[index - 1U]);
		if (found == NULL)
			return NULL;
	}

	/* The windows, as a press would find them. */
	if (found == NULL) {
		if (server->glass)
			found = kwl_glass_window_at(server, x, y);
		else
			found = window_plain_at(server, x, y);
	}

	/* Nothing under the point. */
	if (found == NULL)
		return NULL;

	/* A sheet is its window's. */
	found = window_sheet_root(found);
	selectable = window_selectable(server, found);
	if (!selectable)
		return NULL;

	/* Succeeded: the window under the point. */
	return found;
}

/*
 * Tells whether a surface belongs to the kept window: itself, a sub-surface, a
 * popup or a sheet of it.
 */
int
kwl_record_window_owns(
	struct kwl_object *surface)
{
	/* Nothing is kept, or there is no surface. */
	if (record_window.window == NULL || surface == NULL)
		return 0;

	/* Up from a sub-surface, then from a popup to its window, then from a sheet to its window. */
	while (surface->sub_parent != NULL)
		surface = surface->sub_parent;

	/* A popup belongs to its window. */
	if (surface->role != NULL &&
	    surface->role->top != NULL &&
	    surface->role->top->kind == KWL_POPUP)
		surface = kwl_popup_root(surface);
	if (surface == NULL)
		return 0;

	/* A sheet to the window it hangs from. */
	surface = window_sheet_root(surface);

	/* Another window's. */
	if (surface != record_window.window)
		return 0;

	/* Succeeded: it is the kept one's. */
	return 1;
}

/*
 * Gives a window's body on the desktop: where its image lies and its size in
 * units, cut to the window geometry when the client set one (its own
 * shadows left out).  Returns 0, or ENOENT while there is nothing to draw.
 */
int
kwl_record_window_rect(
	struct kwl_server *server,
	struct kwl_object *window,
	VkRect2D *rect)
{
	const struct kwl_import *image;
	uint32_t width;
	uint32_t height;
	int64_t left;
	int64_t top;
	int64_t right;
	int64_t bottom;
	int32_t x;
	int32_t y;

	/* A mapped window with an image that can be sampled. */
	if (window == NULL ||
	    window->dead ||
	    window->client->fatal ||
	    !window->mapped ||
	    window->current == NULL)
		return ENOENT;
	image = kwl_compose_surface_image(window);
	if (image == NULL)
		return ENOENT;

	/* A window without a size of its own is its image. */
	kwl_surface_size(window, &width, &height);
	if (width == 0U || height == 0U) {
		width = image->width;
		height = image->height;
	}

	/* The window geometry, inside the surface. */
	left = 0;
	top = 0;
	right = width;
	bottom = height;
	if (window->geometry_set) {
		if (window->geometry[0] > left)
			left = window->geometry[0];

		/* The top edge. */
		if (window->geometry[1] > top)
			top = window->geometry[1];

		/* The right edge. */
		if ((int64_t)window->geometry[0] + window->geometry[2] < right)
			right = (int64_t)window->geometry[0] + window->geometry[2];

		/* The bottom edge. */
		if ((int64_t)window->geometry[1] + window->geometry[3] < bottom)
			bottom = (int64_t)window->geometry[1] + window->geometry[3];

		/* A geometry that leaves nothing is not taken. */
		if (right <= left || bottom <= top) {
			left = 0;
			top = 0;
			right = width;
			bottom = height;
		}
	}

	/* Succeeded: that part where the image is drawn. */
	window_origin(server, window, &x, &y);
	rect->offset.x = x + (int32_t)left;
	rect->offset.y = y + (int32_t)top;
	rect->extent.width = (uint32_t)(right - left);
	rect->extent.height = (uint32_t)(bottom - top);
	return 0;
}

/*
 * Gives a window's picture's size: its body at its display's scale, rounded
 * down to even pixels.  Returns 0, ERANGE when a side is too small, E2BIG
 * when one is more than the GPU or the recorder takes, or ENOENT.
 */
int
kwl_record_window_ready(
	struct kwl_server *server,
	struct kwl_object *window,
	VkExtent2D *extent)
{
	VkRect2D rect;
	unsigned scale;
	int32_t width;
	int32_t height;
	uint32_t most;
	int error;

	/* Its body now. */
	error = kwl_record_window_rect(server, window, &rect);
	if (error != 0)
		return error;

	/* In the pixels of its display, rounded down to even. */
	scale = window_scale(server, window);
	width = kwl_scale_snap((int32_t)rect.extent.width, scale);
	height = kwl_scale_snap((int32_t)rect.extent.height, scale);
	extent->width = (uint32_t)width & ~1U;
	extent->height = (uint32_t)height & ~1U;
	if (extent->width < KWL_RECORD_WINDOW_LEAST || extent->height < KWL_RECORD_WINDOW_LEAST)
		return ERANGE;

	/* Nor more than an image or the recorder takes (a viewport may claim any size). */
	most = WINDOW_SIDE_MOST;
	if (server->gpu_device.max_dimension != 0U && server->gpu_device.max_dimension < most)
		most = server->gpu_device.max_dimension;

	/* More than can be made or taken. */
	if (extent->width > most || extent->height > most)
		return E2BIG;

	/* Succeeded: it can be recorded. */
	return 0;
}

/*
 * Makes the picture of the window at its size now.
 */
int
kwl_record_window_open(
	struct kwl_server *server,
	struct kwl_object *window)
{
	struct kwl_compose *compose;
	VkExtent2D extent;
	VkRect2D rect;
	VkResult result;
	int error;

	/* The sizes; a picture of an earlier recording is gone. */
	kwl_record_window_close(server);
	error = kwl_record_window_ready(server, window, &extent);
	if (error != 0)
		return error;

	/* The body the picture is of. */
	error = kwl_record_window_rect(server, window, &rect);
	if (error != 0)
		return error;

	/* The pass, then the image it draws into. */
	compose = server->compose;
	record_window.device = compose->device;
	result = window_make_pass(compose);
	if (result == VK_SUCCESS)
		result = window_make_image(compose, &extent);

	/* The pass or the image could not be made. */
	if (result != VK_SUCCESS) {
		printf("KWL RECORD window picture result=%d\n", (int)result);
		kwl_record_window_close(server);
		return EIO;
	}

	/* Succeeded: it is drawn from the first picture on. */
	record_window.window = window;
	record_window.extent = extent;
	record_window.size = rect.extent;
	return 0;
}

/*
 * Gives a mark of what the window's picture would hold now: the surfaces
 * drawn, their commits, places and sizes, and the pointer as far as the
 * picture takes it.  It is never 0, and two looks give the same mark when the
 * picture would be the same.
 */
uint64_t
kwl_record_window_mark(
	struct kwl_server *server)
{
	struct kwl_object *sheets[WINDOW_SHEETS];
	struct kwl_object *popups[WINDOW_POPUPS];
	struct kwl_object *window;
	struct kwl_object *root;
	VkRect2D rect;
	uint64_t mark;
	unsigned scale;
	unsigned count;
	unsigned index;
	int32_t x;
	int32_t y;
	int32_t left;
	int32_t top;
	int error;

	/* The ground's appearance, and the body's size and scale. */
	mark = mark_word(MARK_START, server->dark);
	window = record_window.window;
	if (window == NULL)
		return mark | 1U;

	/* A window that cannot be drawn now marks as none. */
	error = kwl_record_window_rect(server, window, &rect);
	if (error != 0)
		return mark | 1U;

	/* The body's size and the scale. */
	mark = mark_word(mark, rect.extent.width);
	mark = mark_word(mark, rect.extent.height);
	scale = window_scale(server, window);
	mark = mark_word(mark, scale);

	/* The window and its sheets, from the body's corner: where the window lies on the desktop is not in the picture. */
	window_origin(server, window, &x, &y);
	mark = mark_surface(mark, window, x - rect.offset.x, y - rect.offset.y, 0U);
	count = window_sheets(server, window, sheets);
	for (index = 0U; index < count; index++) {
		window_origin(server, sheets[index], &x, &y);
		mark = mark_surface(mark, sheets[index], x - rect.offset.x, y - rect.offset.y, 0U);
	}

	/* The popups. */
	count = window_popups(server, window, popups);
	for (index = 0U; index < count; index++) {
		root = kwl_popup_offset(popups[index], &left, &top);
		if (root == NULL)
			continue;

		/* At its place on the window. */
		window_origin(server, root, &x, &y);
		mark = mark_surface(mark, popups[index], x + left - rect.offset.x, y + top - rect.offset.y, 0U);
	}

	/* Succeeded: with the pointer over them. */
	mark = mark_pointer(server, mark, window, &rect);
	return mark | 1U;
}

/*
 * Records the drawing of the window's picture and gives its image.
 */
VkImage
kwl_record_window_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	struct kwl_object *window;
	VkExtent2D extent;
	VkRect2D rect;
	int error;
	int changed;

	/* Only a window with a picture made for it. */
	window = record_window.window;
	if (window == NULL || record_window.image == VK_NULL_HANDLE)
		return VK_NULL_HANDLE;

	/* A window that is not there to be drawn. */
	error = kwl_record_window_rect(server, window, &rect);
	if (error != 0)
		return VK_NULL_HANDLE;

	/* A window of another size, or one now too small, ends the recording; a size that cannot be read is told as none. */
	changed = 0;
	extent.width = 0;
	extent.height = 0;
	error = kwl_record_window_ready(server, window, &extent);
	if (error != 0)
		changed = 1;

	/* Another size of picture. */
	if (extent.width != record_window.extent.width || extent.height != record_window.extent.height)
		changed = 1;

	/* Another size of window. */
	if (rect.extent.width != record_window.size.width || rect.extent.height != record_window.size.height)
		changed = 1;

	/* A change of size ends the recording. */
	if (changed) {
		printf("KWL RECORD window resized width=%u height=%u\n", extent.width, extent.height);
		kwl_record_stop(server, KWL_RECORD_RESIZED);
		return VK_NULL_HANDLE;
	}

	/* Succeeded: the image, once the list has drawn it. */
	window_pass(server, command, window, &rect);
	return record_window.image;
}

/*
 * Adds the recorded window's popups that are not listed yet (those of a window
 * not shown).
 */
unsigned
kwl_record_window_collect(
	struct kwl_server *server,
	struct kwl_object **surfaces,
	unsigned count,
	unsigned capacity)
{
	struct kwl_object *popups[WINDOW_POPUPS];
	unsigned found;
	unsigned index;
	unsigned at;

	/* Nothing without a window. */
	if (record_window.window == NULL)
		return count;

	/* Each popup of it, once. */
	found = window_popups(server, record_window.window, popups);
	for (index = 0U; index < found; index++) {
		for (at = 0U; at < count; at++) {
			if (surfaces[at] == popups[index])
				break;
		}

		/* Listed already, or no room. */
		if (at < count || count == capacity)
			continue;

		/* At the end of the list. */
		surfaces[count] = popups[index];
		count++;
	}

	/* Succeeded: the list's length. */
	return count;
}

/*
 * Forgets the window when its surface unmaps or goes, ending a recording of
 * it.
 */
void
kwl_record_window_gone(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	/* Only the kept one. */
	if (surface == NULL || surface != record_window.window)
		return;

	/* Its pointer is let go before the recording ends. */
	record_window.window = NULL;
	server->dirty = 1;
	kwl_record_stop(server, KWL_RECORD_CLOSED);
}

/*
 * Releases the picture's image and pass.
 */
void
kwl_record_window_close(
	struct kwl_server *server)
{
	VkDevice device;

	/* Nothing was made. */
	(void)server;
	device = record_window.device;
	if (device == VK_NULL_HANDLE)
		return;

	/* Each part that was made. */
	if (record_window.framebuffer != VK_NULL_HANDLE)
		vkDestroyFramebuffer(device, record_window.framebuffer, NULL);

	/* The view. */
	if (record_window.view != VK_NULL_HANDLE)
		vkDestroyImageView(device, record_window.view, NULL);

	/* The image. */
	if (record_window.image != VK_NULL_HANDLE)
		vkDestroyImage(device, record_window.image, NULL);

	/* Its memory. */
	if (record_window.memory != VK_NULL_HANDLE)
		vkFreeMemory(device, record_window.memory, NULL);

	/* The pass. */
	if (record_window.pass != VK_NULL_HANDLE)
		vkDestroyRenderPass(device, record_window.pass, NULL);

	/* Nothing is left of the picture. */
	record_window.framebuffer = VK_NULL_HANDLE;
	record_window.view = VK_NULL_HANDLE;
	record_window.image = VK_NULL_HANDLE;
	record_window.memory = VK_NULL_HANDLE;
	record_window.pass = VK_NULL_HANDLE;
	record_window.device = VK_NULL_HANDLE;
}

/* Tells whether a surface is a window of the desktop shown that is not minimized. */
static int
window_selectable(
	const struct kwl_server *server,
	const struct kwl_object *surface)
{
	/* A live, mapped toplevel. */
	if (surface == NULL ||
	    surface->dead ||
	    !surface->mapped ||
	    surface->kind != KWL_SURFACE)
		return 0;
	if (surface->role == NULL ||
	    surface->role->top == NULL ||
	    surface->role->top->kind != KWL_TOPLEVEL)
		return 0;

	/* On the desktop shown, in sight. */
	if (surface->minimized || surface->desktop != server->desktop)
		return 0;

	/* Succeeded: it can be chosen. */
	return 1;
}

/* Gives the window a surface hangs under through its sheets: itself when it is no sheet. */
static struct kwl_object *
window_sheet_root(
	struct kwl_object *surface)
{
	struct kwl_object *parent;
	unsigned depth;

	/* Up one parent at a time, no further than a client's loop of them could lead. */
	for (depth = 0U; depth < WINDOW_NESTED; depth++) {
		parent = kwl_sheet_parent(surface);
		if (parent == NULL)
			break;

		/* One level up. */
		surface = parent;
	}

	/* Succeeded: the window. */
	return surface;
}

/* Finds the plain look's topmost window at a point: each at its place, as large as it is shown. */
static struct kwl_object *
window_plain_at(
	struct kwl_server *server,
	int32_t x,
	int32_t y)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *found;
	uint32_t width;
	uint32_t height;
	int selectable;

	/* The one mapped last, of those holding the point. */
	found = NULL;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;

		/* The client's surfaces. */
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			selectable = window_selectable(server, surface);
			if (!selectable)
				continue;

			/* Those holding the point. */
			kwl_surface_size(surface, &width, &height);
			if (x < surface->x ||
			    y < surface->y ||
			    x >= surface->x + (int32_t)width ||
			    y >= surface->y + (int32_t)height)
				continue;
			if (found != NULL && surface->map_order < found->map_order)
				continue;

			/* The later one so far. */
			found = surface;
		}
	}

	/* Succeeded: the window, or NULL. */
	return found;
}

/* Gives where a window's (or a sheet's) image is drawn on the desktop, shown or not. */
static void
window_origin(
	struct kwl_server *server,
	struct kwl_object *surface,
	int32_t *x,
	int32_t *y)
{
	/* The glass look's body (docked, a sheet under its parent's title), else the window's place. */
	*x = surface->x;
	*y = surface->y;
	if (server->glass)
		(void)kwl_glass_body_origin(server, surface, x, y);
}

/* Gives the scale of the display a window is on. */
static unsigned
window_scale(
	const struct kwl_server *server,
	struct kwl_object *window)
{
	unsigned output;
	unsigned scale;

	/* A head's own scale, else the main output's. */
	scale = server->scale120;
	output = kwl_window_output(window);
	if (output != KWL_PLANE_ANCHOR &&
	    output <= KWL_HEADS &&
	    server->compose != NULL &&
	    server->compose->heads[output - 1U].scale120 != 0U)
		scale = server->compose->heads[output - 1U].scale120;
	if (scale == 0U)
		scale = KWL_SCALE_ONE;

	/* Succeeded: in 120ths. */
	return scale;
}

/* Collects a window's sheets, the one mapped last at the end. */
static unsigned
window_sheets(
	const struct kwl_server *server,
	const struct kwl_object *window,
	struct kwl_object **sheets)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *parent;
	struct kwl_object *root;
	unsigned count;
	unsigned index;
	unsigned at;

	/* Every mapped surface with an image that hangs under the window as a sheet, or under one of its sheets. */
	count = 0U;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;

		/* The client's surfaces. */
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind != KWL_SURFACE ||
			    surface->dead ||
			    !surface->mapped ||
			    surface->current == NULL)
				continue;
			parent = kwl_sheet_parent(surface);
			if (parent == NULL || count == WINDOW_SHEETS)
				continue;

			/* Only those of this window. */
			root = window_sheet_root(surface);
			if (root != window)
				continue;

			/* In the order mapped. */
			at = count;
			while (at > 0U && sheets[at - 1U]->map_order > surface->map_order)
				at--;

			/* Makes room at its place. */
			for (index = count; index > at; index--)
				sheets[index] = sheets[index - 1U];

			/* In its place. */
			sheets[at] = surface;
			count++;
		}
	}

	/* Succeeded: how many. */
	return count;
}

/* Collects the open popups of a window and of its sheets, shown or not, in the order made. */
static unsigned
window_popups(
	struct kwl_server *server,
	const struct kwl_object *window,
	struct kwl_object **popups)
{
	const struct kwl_import *image;
	struct kwl_client *client;
	struct kwl_object *object;
	struct kwl_object *surface;
	struct kwl_object *root;
	unsigned count;
	unsigned index;
	unsigned at;

	/* Every live popup with an image whose chain hangs from the window. */
	count = 0U;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;

		/* The client's popups. */
		for (object = client->objects; object != NULL; object = object->next) {
			if (object->kind != KWL_POPUP ||
			    object->dead ||
			    object->popup_closed ||
			    object->surface == NULL)
				continue;
			surface = object->surface;
			if (surface->dead || surface->current == NULL)
				continue;

			/* Only one with an image. */
			image = kwl_compose_surface_image(surface);
			if (image == NULL)
				continue;

			/* Its window, or a sheet's. */
			root = kwl_popup_root(surface);
			if (root == NULL)
				continue;

			/* A sheet's popup is its window's. */
			root = window_sheet_root(root);
			if (root != window || count == WINDOW_POPUPS)
				continue;

			/* In the order made. */
			at = count;
			while (at > 0U && popups[at - 1U]->role->top->popup_order > object->popup_order)
				at--;

			/* Makes room at its place. */
			for (index = count; index > at; index--)
				popups[index] = popups[index - 1U];

			/* In its place. */
			popups[at] = surface;
			count++;
		}
	}

	/* Succeeded: how many. */
	return count;
}

/* Draws a surface's image between its sub-surfaces below and above it. */
static void
window_draw_surface(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *surface,
	int32_t x,
	int32_t y)
{
	const struct kwl_import *image;

	/* As the plain look draws a window. */
	kwl_subsurface_draw(server, command, surface, (float)x, (float)y, 1.0f, 1.0f, 0U);
	image = kwl_compose_surface_image(surface);
	if (image != NULL)
		kwl_compose_surface_quad(server, command, surface, image, x, y);

	/* The sub-surfaces above. */
	kwl_subsurface_draw(server, command, surface, (float)x, (float)y, 1.0f, 1.0f, 1U);
}

/*
 * Tells whether a screen, menu or dialog of the compositor's has the pointer:
 * App Home, Wiseview, the switchers, an open menu or panel, or a dialog that
 * is not a system one (those keep the pointer's place secret, input-secret.c).
 */
static int
window_covered(
	struct kwl_server *server)
{
	float home;
	int open;

	/* App Home, opening, open or closing. */
	home = kwl_home_progress(server);
	if (home > 0.0f || server->home_to > 0.0f)
		return 1;

	/* Wiseview, the application switcher and the placement's menu. */
	if (server->wiseview_gesture ||
	    server->wiseview > 0.0f ||
	    server->wiseview_moving)
		return 1;
	if (server->switcher.on || server->apps_bar.state == KWL_APPS_SHOWN)
		return 1;

	/* The placement's menu. */
	open = kwl_arrange_showing(server);
	if (open)
		return 1;

	/* A menu of a title bar, or of the system bar's parts. */
	open = kwl_menu_is_open();
	if (open)
		return 1;

	/* The network's. */
	open = kwl_network_is_open();
	if (open)
		return 1;

	/* The Bluetooth's. */
	open = kwl_bluetooth_is_open();
	if (open)
		return 1;

	/* The cloud's. */
	open = kwl_cloud_is_open();
	if (open)
		return 1;

	/* The power menu. */
	open = kwl_power_menu_is_open();
	if (open)
		return 1;

	/* The volume. */
	open = kwl_volume_is_open();
	if (open)
		return 1;

	/* The status panel. */
	open = kwl_status_panel_is_open();
	if (open)
		return 1;

	/* The list of notifications. */
	open = kwl_notify_log_showing();
	if (open)
		return 1;

	/* The pairing's window and the power dialog. */
	open = kwl_bluetooth_ask_showing();
	if (open)
		return 1;

	/* The power dialog. */
	open = kwl_power_dialog_showing(server);
	if (open)
		return 1;

	/* Succeeded: nothing of the compositor's holds it. */
	return 0;
}

/* Tells what the window's picture takes of the pointer now. */
static unsigned
window_pointer(
	struct kwl_server *server,
	const struct kwl_object *window)
{
	struct kwl_object *under;
	int hidden;
	int on_keys;
	int covered;

	/* Only while the pointer is over this window. */
	under = kwl_record_window_at(server, server->pointer_x, server->pointer_y);
	if (under != window)
		return WINDOW_POINTER_NONE;

	/* A place that tells what is typed: a secret's, or a key of the on-screen keyboard. */
	hidden = kwl_pointer_hidden(server);
	if (hidden)
		return WINDOW_POINTER_NONE;

	/* A key of the on-screen keyboard. */
	on_keys = kwl_keyboard_at(server->pointer_x, server->pointer_y);
	if (on_keys)
		return WINDOW_POINTER_NONE;

	/* A screen, menu or dialog of the compositor's over the window. */
	covered = window_covered(server);
	if (covered)
		return WINDOW_POINTER_NONE;

	/* Another client's drag, whose icon is not this window's to show. */
	if (server->dnd_active &&
	    (server->dnd_origin == NULL ||
	     server->dnd_origin->client != window->client))
		return WINDOW_POINTER_ARROW;

	/* Succeeded: the cursor. */
	return WINDOW_POINTER_CURSOR;
}

/* Draws what the window's picture holds: the window, its sheets, its popups and the cursor over it. */
static void
window_draw_parts(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *window)
{
	struct kwl_object *sheets[WINDOW_SHEETS];
	struct kwl_object *popups[WINDOW_POPUPS];
	struct kwl_object *root;
	unsigned count;
	unsigned index;
	unsigned pointer;
	int32_t x;
	int32_t y;
	int32_t left;
	int32_t top;

	/* The window. */
	window_origin(server, window, &x, &y);
	window_draw_surface(server, command, window, x, y);

	/* Its sheets over it. */
	count = window_sheets(server, window, sheets);
	for (index = 0U; index < count; index++) {
		window_origin(server, sheets[index], &x, &y);
		window_draw_surface(server, command, sheets[index], x, y);
	}

	/* The popups over those, each at its place from its window's body. */
	count = window_popups(server, window, popups);
	for (index = 0U; index < count; index++) {
		root = kwl_popup_offset(popups[index], &left, &top);
		if (root == NULL)
			continue;

		/* At its place on the window. */
		window_origin(server, root, &x, &y);
		window_draw_surface(server, command, popups[index], x + left, y + top);
	}

	/* The pointer, as far as it is the window's. */
	pointer = window_pointer(server, window);
	if (pointer == WINDOW_POINTER_CURSOR)
		kwl_compose_cursor(server, command);

	/* Another client's drag: the arrow alone. */
	if (pointer == WINDOW_POINTER_ARROW)
		kwl_compose_arrow(server, command);
}

/*
 * Records the pass on the window's picture, before the frame's own.  The
 * view is the window's body on the plane, shown at its pixels; every state
 * the drawing reads is set for the pass and given back.
 */
static void
window_pass(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *window,
	const VkRect2D *rect)
{
	struct kwl_compose *compose;
	struct kwl_draw_counts counts;
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkViewport viewport;
	VkRect2D scissor;
	VkRect2D scissor_saved;
	VkFramebuffer framebuffer_saved;
	VkDescriptorSet backdrop_saved;
	VkDeviceSize offset;
	VkImageMemoryBarrier barrier;
	unsigned recording_saved;
	unsigned section_saved;
	unsigned backdrop_recording_saved;
	unsigned output_saved;
	unsigned clips_saved;
	int32_t view_x_saved;
	int32_t view_y_saved;
	uint32_t view_width_saved;
	uint32_t view_height_saved;
	float opacity_saved;

	/* The state the pass changes. */
	compose = server->compose;
	opacity_saved = server->window_opacity;
	counts = server->draw_counts;
	section_saved = server->draw_section;
	scissor_saved = compose->scissor_now;
	framebuffer_saved = compose->framebuffer_now;
	backdrop_saved = compose->backdrop_set;
	backdrop_recording_saved = compose->backdrop_recording;
	recording_saved = server->hover_recording;
	clips_saved = compose->clip_count;
	output_saved = server->view_output;
	view_x_saved = server->view_x;
	view_y_saved = server->view_y;
	view_width_saved = server->view_width;
	view_height_saved = server->view_height;

	/* A see-through window lies on a plain ground of the appearance. */
	memset(&clear, 0, sizeof(clear));
	clear.color.float32[0] = 242.0f / 255.0f;
	clear.color.float32[1] = 243.0f / 255.0f;
	clear.color.float32[2] = 245.0f / 255.0f;
	clear.color.float32[3] = 1.0f;
	if (server->dark) {
		clear.color.float32[0] = 30.0f / 255.0f;
		clear.color.float32[1] = 31.0f / 255.0f;
		clear.color.float32[2] = 34.0f / 255.0f;
	}

	/* The earlier frames' copies from the picture are done before it is drawn again. */
	kwl_list_pipeline_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0U, 0U, NULL, 0U, NULL, 0U, NULL);

	/* The pass on the picture. */
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass = record_window.pass;
	pass.framebuffer = record_window.framebuffer;
	pass.renderArea.extent = record_window.extent;
	pass.clearValueCount = 1U;
	pass.pClearValues = &clear;
	kwl_list_begin_render_pass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
	kwl_compose_bind_forget(compose);
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)record_window.extent.width;
	viewport.height = (float)record_window.extent.height;
	viewport.maxDepth = 1.0f;
	kwl_list_set_viewport(command, 0U, 1U, &viewport);
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent = record_window.extent;
	compose->scissor_now = scissor;
	kwl_list_set_scissor(command, 0U, 1U, &scissor);
	offset = 0U;
	kwl_list_bind_vertex_buffers(command, 0U, 1U, &compose->corners, &offset);

	/* The window's part of the plane, at its pixels: no damage rectangles, no hover tests. */
	compose->framebuffer_now = record_window.framebuffer;
	compose->backdrop_set = VK_NULL_HANDLE;
	compose->backdrop_recording = 0U;
	compose->clip_count = 0U;
	server->hover_recording = 0U;
	server->view_output = kwl_window_output(window);
	server->view_x = rect->offset.x;
	server->view_y = rect->offset.y;
	server->view_width = rect->extent.width;
	server->view_height = rect->extent.height;
	server->view_pixels_width = record_window.extent.width;
	server->view_pixels_height = record_window.extent.height;
	server->view_pixels_scale120 = window_scale(server, window);

	/* The window's own parts, not thinned by the windows' opacity setting, which its body is not. */
	server->window_opacity = 1.0f;
	window_draw_parts(server, command, window);
	kwl_batch_flush(server, command);
	kwl_list_end_render_pass(command);
	kwl_compose_bind_forget(compose);

	/* The drawn picture is left to be copied from. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = record_window.image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	kwl_list_pipeline_barrier(command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	/* The state given back. */
	server->view_pixels_width = 0U;
	server->view_pixels_height = 0U;
	server->view_pixels_scale120 = 0U;
	server->view_output = output_saved;
	server->view_x = view_x_saved;
	server->view_y = view_y_saved;
	server->view_width = view_width_saved;
	server->view_height = view_height_saved;
	server->window_opacity = opacity_saved;
	compose->clip_count = clips_saved;
	compose->scissor_now = scissor_saved;
	compose->framebuffer_now = framebuffer_saved;
	compose->backdrop_set = backdrop_saved;
	compose->backdrop_recording = backdrop_recording_saved;
	server->hover_recording = recording_saved;
	server->draw_section = section_saved;
	server->draw_counts = counts;
}

/*
 * Makes the pass of the window's picture: one attachment of the output's
 * format, cleared, with the output's pass's one dependency, so that the
 * frame's pipelines draw into it (the render passes are compatible).
 */
static VkResult
window_make_pass(
	struct kwl_compose *compose)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependency;
	VkRenderPassCreateInfo pass;
	VkResult result;

	/* One colour attachment. */
	memset(&attachment, 0, sizeof(attachment));
	attachment.format = compose->format;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&reference, 0, sizeof(reference));
	reference.attachment = 0U;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;

	/* Written after the colour output before it, as the output's pass is. */
	memset(&dependency, 0, sizeof(dependency));
	dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
	dependency.dstSubpass = 0U;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

	/* The pass. */
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	pass.attachmentCount = 1U;
	pass.pAttachments = &attachment;
	pass.subpassCount = 1U;
	pass.pSubpasses = &subpass;
	pass.dependencyCount = 1U;
	pass.pDependencies = &dependency;
	result = vkCreateRenderPass(compose->device, &pass, NULL, &record_window.pass);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: the pass is made. */
	return VK_SUCCESS;
}

/* Makes the picture's image, its memory, view and framebuffer. */
static VkResult
window_make_image(
	struct kwl_compose *compose,
	const VkExtent2D *extent)
{
	VkPhysicalDeviceMemoryProperties memory;
	VkMemoryRequirements requirements;
	VkImageCreateInfo image;
	VkMemoryAllocateInfo allocate;
	VkImageViewCreateInfo view;
	VkFramebufferCreateInfo framebuffer;
	uint32_t index;
	VkResult result;

	/* The image: drawn into and copied from. */
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = compose->format;
	image.extent.width = extent->width;
	image.extent.height = extent->height;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(compose->device, &image, NULL, &record_window.image);
	if (result != VK_SUCCESS)
		return result;

	/* Device memory for it: the device's own type first, else any it takes. */
	vkGetImageMemoryRequirements(compose->device, record_window.image, &requirements);
	vkGetPhysicalDeviceMemoryProperties(compose->physical, &memory);
	for (index = 0U; index < memory.memoryTypeCount; index++) {
		if ((requirements.memoryTypeBits & (1U << index)) != 0U &&
		    (memory.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0U)
			break;
	}

	/* Else any type it takes. */
	if (index == memory.memoryTypeCount) {
		for (index = 0U; index < memory.memoryTypeCount; index++) {
			if ((requirements.memoryTypeBits & (1U << index)) != 0U)
				break;
		}
	}

	/* No type takes it. */
	if (index == memory.memoryTypeCount)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;

	/* The image's one memory. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = index;
	result = vkAllocateMemory(compose->device, &allocate, NULL, &record_window.memory);
	if (result != VK_SUCCESS)
		return result;

	/* Bound to the image. */
	result = vkBindImageMemory(compose->device, record_window.image, record_window.memory, 0U);
	if (result != VK_SUCCESS)
		return result;

	/* Its view and framebuffer. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = record_window.image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = compose->format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(compose->device, &view, NULL, &record_window.view);
	if (result != VK_SUCCESS)
		return result;

	/* The framebuffer the pass draws into. */
	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer.renderPass = record_window.pass;
	framebuffer.attachmentCount = 1U;
	framebuffer.pAttachments = &record_window.view;
	framebuffer.width = extent->width;
	framebuffer.height = extent->height;
	framebuffer.layers = 1U;
	result = vkCreateFramebuffer(compose->device, &framebuffer, NULL, &record_window.framebuffer);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: the picture can be drawn into. */
	return VK_SUCCESS;
}

/* Mixes one value into a mark. */
static uint64_t
mark_word(
	uint64_t mark,
	uint64_t word)
{
	unsigned index;

	/* Byte by byte. */
	for (index = 0U; index < 8U; index++) {
		mark ^= (word >> (index * 8U)) & 0xffU;
		mark *= MARK_PRIME;
	}

	/* Succeeded: the mark with it. */
	return mark;
}

/* Mixes a surface drawn at a place, and its sub-surfaces at theirs, into a mark. */
static uint64_t
mark_surface(
	uint64_t mark,
	const struct kwl_object *surface,
	int32_t x,
	int32_t y,
	unsigned depth)
{
	const struct kwl_object *child;
	uint32_t width;
	uint32_t height;

	/* The surface, its latest commit, its place and size. */
	kwl_surface_size(surface, &width, &height);
	mark = mark_word(mark, (uint64_t)(uintptr_t)surface);
	mark = mark_word(mark, surface->adoptions);
	mark = mark_word(mark, (uint32_t)x);
	mark = mark_word(mark, (uint32_t)y);
	mark = mark_word(mark, width);
	mark = mark_word(mark, height);
	if (depth >= WINDOW_DEPTH)
		return mark;

	/* Its sub-surfaces in their order, each on its side. */
	for (child = surface->sub_children; child != NULL; child = child->sub_next) {
		if (child->dead || child->current == NULL)
			continue;

		/* Its side of the parent. */
		mark = mark_word(mark, child->sub_above);
		mark = mark_surface(mark, child, x + child->sub_x, y + child->sub_y, depth + 1U);
	}

	/* Succeeded: the mark with them. */
	return mark;
}

/* Mixes what the picture takes of the pointer into a mark. */
static uint64_t
mark_pointer(
	struct kwl_server *server,
	uint64_t mark,
	const struct kwl_object *window,
	const VkRect2D *rect)
{
	const struct kwl_object *surface;
	unsigned pointer;

	/* Nothing of a pointer the picture does not take: its moves elsewhere change nothing. */
	pointer = window_pointer(server, window);
	mark = mark_word(mark, pointer);
	if (pointer == WINDOW_POINTER_NONE)
		return mark;

	/* Its place on the window. */
	mark = mark_word(mark, (uint32_t)(server->pointer_x - rect->offset.x));
	mark = mark_word(mark, (uint32_t)(server->pointer_y - rect->offset.y));
	mark = mark_word(mark, server->pointer_unmoved);
	if (pointer == WINDOW_POINTER_ARROW)
		return mark;

	/* What the cursor looks like. */
	mark = mark_word(mark, server->cursor_hidden);
	mark = mark_word(mark, (uint64_t)(uintptr_t)server->cursor_client);
	surface = server->cursor_surface;
	mark = mark_word(mark, (uint64_t)(uintptr_t)surface);
	if (surface != NULL)
		mark = mark_word(mark, surface->adoptions);

	/* The hotspot, the shape and the frame's edges. */
	mark = mark_word(mark, (uint32_t)server->cursor_hotspot_x);
	mark = mark_word(mark, (uint32_t)server->cursor_hotspot_y);
	mark = mark_word(mark, server->cursor_shape);
	mark = mark_word(mark, server->frame_edges);

	/* The window's own drag: its icon and what the drop would do. */
	mark = mark_word(mark, server->dnd_active);
	if (!server->dnd_active)
		return mark;

	/* The drag's state and icon. */
	mark = mark_word(mark, server->dnd_state);
	surface = server->dnd_icon;
	mark = mark_word(mark, (uint64_t)(uintptr_t)surface);
	if (surface != NULL) {
		mark = mark_word(mark, surface->adoptions);
		mark = mark_word(mark, (uint32_t)surface->offset_x);
		mark = mark_word(mark, (uint32_t)surface->offset_y);
	}

	/* Succeeded: the mark with the cursor. */
	return mark;
}
