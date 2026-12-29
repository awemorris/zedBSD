/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Persistence of user-chosen pane widths via the desktop's application settings
 * (kl_settings_*).
 *
 * Kept separate from panes.c so host layout, input, and drawing tests can link
 * panes.c without kl_settings_*.
 */

#include "panes.h"

#include <errno.h>

/* Range of valid saved pane widths in logical units (0 means default). */
#define PN_KEEP_WIDTH_MIN	0
#define PN_KEEP_WIDTH_MAX	2000

static int pn_keep_clamp_save(const struct pn_spec *spec, int chosen);

/*
 * Loads saved pane widths for an application from its settings file.
 *
 * Values outside 0..2000 are treated as 0 (application default); a missing or
 * unreadable settings store leaves chosen widths at 0.
 */
void
pn_keep_load(
	struct pn_panes *panes,
	const char *app)
{
	struct kl_settings *settings;
	unsigned index;
	int width;

	/* Does nothing on missing arguments or uninitialized panes. */
	if (panes == NULL || app == NULL || panes->specs == NULL || panes->count == 0U)
		return;

	/* Opens the application's own settings file without requiring a Wayland display. */
	settings = kl_settings_open(NULL, app);
	if (settings == NULL)
		return;

	/* Reads each pane's configured key, rejecting values outside 0..2000 as default. */
	for (index = 0U; index < panes->count; index++) {
		if (panes->specs[index].key == NULL)
			continue;
		width = kl_settings_get_int(settings, panes->specs[index].key, 0);
		if (width < PN_KEEP_WIDTH_MIN || width > PN_KEEP_WIDTH_MAX)
			width = 0;
		panes->panes[index].chosen = width;
	}

	/* Closes the settings handle once all keys have been read. */
	kl_settings_close(settings);
}

/*
 * Writes due pane width changes to the application's settings file.
 *
 * Saves only panes that are ready (or every pending pane when all is nonzero),
 * resets keys whose chosen width is 0 so their line leaves the file, clears
 * pending flags even on error so failures do not retry every frame, and
 * returns the first errno encountered or 0 on success.
 */
int
pn_keep_save(
	struct pn_panes *panes,
	const char *app,
	uint64_t now_us,
	int all)
{
	struct kl_settings *settings;
	unsigned index;
	unsigned due;
	int value;
	int error;
	int first_error;

	/* Returns immediately when given missing arguments or uninitialized panes. */
	if (panes == NULL || app == NULL || panes->specs == NULL || panes->count == 0U)
		return 0;

	/* Collects which panes are due to be written without opening settings unnecessarily. */
	due = 0U;
	for (index = 0U; index < panes->count; index++) {
		if (!panes->panes[index].save_pending)
			continue;
		if (all != 0 ||
		    panes->panes[index].save_ready ||
		    now_us >= panes->panes[index].save_at_us)
			due |= (1U << index);
	}

	/* Returns at once when nothing is ready to save. */
	if (due == 0U)
		return 0;

	/* Clears pending flags for due panes upfront so a failure will not repeat every frame. */
	for (index = 0U; index < panes->count; index++) {
		if ((due & (1U << index)) == 0U)
			continue;
		panes->panes[index].save_pending = 0;
		panes->panes[index].save_ready = 0;
		panes->panes[index].save_at_us = 0ULL;
	}

	/* Opens the application's settings store; reports the error if it cannot be opened. */
	errno = 0;
	settings = kl_settings_open(NULL, app);
	if (settings == NULL) {
		if (errno != 0)
			return errno;
		return ENOMEM;
	}

	/* Writes or resets each due pane key and captures the first error encountered. */
	first_error = 0;
	for (index = 0U; index < panes->count; index++) {
		if ((due & (1U << index)) == 0U)
			continue;
		if (panes->specs[index].key == NULL)
			continue;
		value = pn_keep_clamp_save(&panes->specs[index], panes->panes[index].chosen);
		if (value == 0) {
			error = kl_settings_reset(settings, panes->specs[index].key, NULL);
		} else {
			error = kl_settings_set_int(settings, panes->specs[index].key, value, NULL);
		}
		if (error != 0 && first_error == 0)
			first_error = error;
	}

	/* Closes the settings store after attempting every due key. */
	kl_settings_close(settings);

	/* Reports the first write error if any key could not be saved. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: all due pane widths are saved. */
	return 0;
}

/* Clamps a pane's chosen width to its specification and 0..2000 for saving (0 means reset). */
static int
pn_keep_clamp_save(
	const struct pn_spec *spec,
	int chosen)
{
	int value;
	int high;

	/* Zero or out-of-range values reset the key to the application's default. */
	if (chosen <= PN_KEEP_WIDTH_MIN || chosen > PN_KEEP_WIDTH_MAX)
		return 0;

	/* Clamps positive chosen widths into [minimum, min(maximum, 2000)]. */
	value = chosen;
	if (value < spec->minimum)
		value = spec->minimum;
	high = spec->maximum;
	if (high > PN_KEEP_WIDTH_MAX)
		high = PN_KEEP_WIDTH_MAX;
	if (value > high)
		value = high;

	/* Reports the clamped width to persist. */
	return value;
}
