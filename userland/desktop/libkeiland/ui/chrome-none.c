/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The title bar of a library window where the compositor draws it (zedBSD and
 * Keiland's Linux and FreeBSD builds): every function of chrome.h does
 * nothing and answers that there is no bar of the window's own.
 */

#include "chrome.h"

#include <stddef.h>

/* Marks a parameter a function here has no use for. */
#define UNUSED_PARAMETER(name)	((void)(name))

/*
 * Makes no bar for the window.
 */
void
keiui_chrome_open(
	struct kl_window *window,
	const char *title)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(title);
}

/*
 * Gives nothing back.
 */
void
keiui_chrome_close(
	struct kl_window *window)
{
	UNUSED_PARAMETER(window);
}

/*
 * Keeps no title: the compositor has it from the toplevel.
 */
void
keiui_chrome_title(
	struct kl_window *window,
	const char *title)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(title);
}

/*
 * Leaves the configured size as the compositor gave it.
 */
void
keiui_chrome_content(
	struct kl_window *window,
	int32_t *width,
	int32_t *height)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);
}

/*
 * Reads no state: there is no bar to draw.
 */
void
keiui_chrome_configure(
	struct kl_window *window,
	const struct wl_array *states)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(states);
}

/*
 * Sends no geometry: the window's is its surface.
 */
void
keiui_chrome_geometry(
	struct kl_window *window)
{
	UNUSED_PARAMETER(window);
}

/*
 * Ignores the decoration mode.
 */
void
keiui_chrome_decoration(
	struct kl_window *window,
	uint32_t mode)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(mode);
}

/*
 * Takes no input device of its own.
 */
void
keiui_chrome_seat(
	struct kl_window *window,
	struct wl_seat *seat,
	uint32_t capabilities)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(seat);
	UNUSED_PARAMETER(capabilities);
}

/*
 * Reports that no surface is a bar's.
 */
int
keiui_chrome_owns(
	struct kl_window *window,
	const struct wl_surface *surface)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(surface);

	/* Not a bar's. */
	return 0;
}

/*
 * Takes no input: every one is the program's.
 */
int
keiui_chrome_take(
	struct kl_window *window,
	const struct kl_window_event *event)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(event);

	/* The program's. */
	return 0;
}

/*
 * Draws nothing.
 */
void
keiui_chrome_update(
	struct kl_window *window)
{
	UNUSED_PARAMETER(window);
}

/*
 * Reports that no bar holds the text input.
 */
int
keiui_chrome_held(
	struct kl_window *window)
{
	UNUSED_PARAMETER(window);

	/* The program has it. */
	return 0;
}
