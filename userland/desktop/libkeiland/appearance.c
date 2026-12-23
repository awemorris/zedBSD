/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The desktop's appearance, light or dark (ws089-p017).
 *
 * The compositor's kl_theme_v1 tells the appearance when it is bound
 * and again whenever the user changes it.  A watch binds it on a queue of
 * the library's own, takes the first appearance with a roundtrip of that
 * queue (no event of the program's runs in it), and then moves to the
 * display's default queue, where the program's dispatch runs its changes.
 *
 * The appearance told last on any watch is the program's: the theme
 * kl_theme_default hands out is made its (theme.c).  Each watch keeps its
 * own too, so that each is called when its own changes.
 *
 * Since version 2 of the global (ws179-p001) the accent the user chose is
 * told after the appearance, and kept and followed the same way; a
 * compositor of version 1 leaves blue.
 *
 * Since version 3 the theme's colours are told after both, and done ends the
 * telling.  All of it is kept aside until done, where it becomes the
 * watch's and the program's together, so that nothing is ever drawn in the
 * colours of two appearances; the watch is called once, and only when
 * something changed.  With a compositor of version 1 or 2 the theme has the
 * library's own colours (artwork/theme-colors.h), which are the ones a
 * compositor of version 3 tells.
 */

#include <keiland/keiland.h>

#include "ui/internal.h"

#include <wayland-client.h>
#include "userland/desktop/libwayland/keiland-theme-v1-client-protocol.h"
#include "userland/desktop/artwork/theme-colors.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The version of the global the library speaks (2: the accent, 3: the colours and done), and the first with done. */
#define APPEARANCE_VERSION	3U
#define APPEARANCE_DONE_VERSION	3U

/* What is told of the desktop's look: the appearance, the accent and the colour of each role (KA_COLOR_*). */
struct appearance_state {
	unsigned appearance;
	unsigned accent;
	uint32_t colors[KA_COLORS];
};

/*
 * One watch: the compositor's object and the version it is bound at, the
 * watch's state, what was told since the last done with the roles told as
 * bits (version 3), and whom to call, which is not done while the watch
 * opens.
 */
struct kl_appearance {
	struct kl_theme_v1 *theme;
	uint32_t version;
	struct appearance_state now;
	struct appearance_state told;
	unsigned told_roles;
	kl_appearance_fn changed;
	void *data;
	int opening;
};

/* The program's state, told last on any watch (its colours are none until one is told); the program's dispatch alone changes it. */
static struct appearance_state appearance_program;

static void appearance_told(void *data, struct kl_theme_v1 *theme, uint32_t appearance);
static void appearance_accent_told(void *data, struct kl_theme_v1 *theme, uint32_t accent);
static void appearance_color_told(void *data, struct kl_theme_v1 *theme, uint32_t role, uint32_t argb);
static void appearance_done_told(void *data, struct kl_theme_v1 *theme);
static void appearance_program_set(unsigned appearance, unsigned accent, const uint32_t *colors);
static void appearance_watch_set(struct kl_appearance *watch, unsigned appearance, unsigned accent, const uint32_t *colors);
static int appearance_state_set(struct appearance_state *state, unsigned appearance, unsigned accent, const uint32_t *colors);

/* The object's callbacks. */
static const struct kl_theme_v1_listener appearance_listener = {
	appearance_told,
	appearance_accent_told,
	appearance_color_told,
	appearance_done_told
};

/*
 * Watches the appearance on a display (keiland.h): binds the global on a
 * queue of the library's own, learns the appearance, and moves the object
 * to the default queue.
 */
int
kl_appearance_open(
	struct wl_display *display,
	kl_appearance_fn changed,
	void *data,
	struct kl_appearance **appearance)
{
	struct keiui_global_search search;
	struct kl_appearance *watch;
	struct wl_event_queue *queue;
	struct wl_registry *wrapper;
	uint32_t version;
	int status;
	int error;

	/* Nothing yet. */
	*appearance = NULL;
	if (display == NULL)
		return EINVAL;

	/* The global. */
	error = keiui_global_find(&search, display, "kl_theme_v1");
	if (error != 0) {
		keiui_global_end(&search);
		return error;
	}

	/* A compositor without the global has the light appearance only. */
	if (search.name == 0U || search.registry == NULL) {
		keiui_global_end(&search);
		return ENOTSUP;
	}

	/* The watch. */
	watch = calloc(1, sizeof(*watch));
	if (watch == NULL) {
		keiui_global_end(&search);
		return ENOMEM;
	}

	/* Whom the watch calls. */
	watch->changed = changed;
	watch->data = data;

	/* The library's queue. */
	queue = wl_display_create_queue(display);
	if (queue == NULL) {
		keiui_global_end(&search);
		free(watch);
		return ENOMEM;
	}

	/* The registry as seen from the queue. */
	wrapper = wl_proxy_create_wrapper(search.registry);
	if (wrapper == NULL) {
		keiui_global_end(&search);
		wl_event_queue_destroy(queue);
		free(watch);
		return ENOMEM;
	}

	/* What the wrapper binds lives on the library's queue. */
	wl_proxy_set_queue((struct wl_proxy *)wrapper, queue);

	/*
	 * The version the compositor, this library and the protocol's
	 * description all speak: the Wayland library that is loaded may be
	 * older than this one, and it cannot take an event it does not describe.
	 */
	version = search.version;
	if (version > APPEARANCE_VERSION)
		version = APPEARANCE_VERSION;
	if (version > (uint32_t)kl_theme_v1_interface.version)
		version = (uint32_t)kl_theme_v1_interface.version;
	if (version == 0U)
		version = 1U;

	/* The binding, on the library's queue. */
	watch->version = version;
	watch->theme = wl_registry_bind(wrapper, search.name, &kl_theme_v1_interface, version);
	wl_proxy_wrapper_destroy(wrapper);
	keiui_global_end(&search);
	if (watch->theme == NULL) {
		wl_event_queue_destroy(queue);
		free(watch);
		return ENOMEM;
	}

	/* The appearance told on the binding, without calling the program. */
	status = kl_theme_v1_add_listener(watch->theme, &appearance_listener, watch);
	watch->opening = 1;
	if (status == 0)
		status = wl_display_roundtrip_queue(display, queue);
	watch->opening = 0;

	/* From now on the program's dispatch runs the changes. */
	wl_proxy_set_queue((struct wl_proxy *)watch->theme, NULL);
	wl_event_queue_destroy(queue);
	if (status < 0) {
		kl_appearance_close(watch);
		return EPROTO;
	}

	/* Succeeded. */
	*appearance = watch;
	return 0;
}

/*
 * Reports a watch's appearance, or the program's for NULL (keiland.h).
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	/* The program's. */
	if (appearance == NULL)
		return appearance_program.appearance;

	/* The watch's. */
	return appearance->now.appearance;
}

/*
 * Reports the program's accent (keiland.h).
 */
unsigned
kl_accent_get(void)
{
	/* The accent told last on any watch. */
	return appearance_program.accent;
}

/*
 * Stops watching (keiland.h).
 */
void
kl_appearance_close(
	struct kl_appearance *appearance)
{
	/* No watch, nothing to stop. */
	if (appearance == NULL)
		return;

	/* The compositor's object, then the watch. */
	if (appearance->theme != NULL)
		kl_theme_v1_destroy(appearance->theme);
	free(appearance);
}

/*
 * Takes an appearance the compositor told (an unknown value is light).  From
 * version 3 it waits for done; before, it takes effect at once: the watch's
 * and the program's become it, the theme handed out follows, and the program
 * is called when the watch's changed (not while the watch opens).
 */
static void
appearance_told(
	void *data,
	struct kl_theme_v1 *theme,
	uint32_t appearance)
{
	struct kl_appearance *watch;
	uint32_t colors[KA_COLORS];
	unsigned told;

	/* The appearance; one this library does not know is light. */
	(void)theme;
	watch = data;
	told = KL_APPEARANCE_LIGHT;
	if (appearance == KL_THEME_V1_APPEARANCE_DARK)
		told = KL_APPEARANCE_DARK;

	/* More is told with it: it waits for the end of that. */
	if (watch->version >= APPEARANCE_DONE_VERSION) {
		watch->told.appearance = told;
		return;
	}

	/* The program's, with the library's own colours, and the watch's. */
	ka_theme_colors(told, colors);
	appearance_program_set(told, appearance_program.accent, colors);
	appearance_watch_set(watch, told, watch->now.accent, colors);
}

/*
 * Takes an accent the compositor told (version 2; one past the last is
 * blue).  From version 3 it waits for done; before, it takes effect at once
 * as an appearance does.
 */
static void
appearance_accent_told(
	void *data,
	struct kl_theme_v1 *theme,
	uint32_t accent)
{
	struct kl_appearance *watch;
	uint32_t colors[KA_COLORS];
	unsigned told;

	/* The accent; one this library does not know is blue. */
	(void)theme;
	watch = data;
	told = KL_ACCENT_BLUE;
	if (accent < KL_ACCENTS)
		told = (unsigned)accent;

	/* More is told with it: it waits for the end of that. */
	if (watch->version >= APPEARANCE_DONE_VERSION) {
		watch->told.accent = told;
		return;
	}

	/* The program's, its appearance as it is, with the library's own colours. */
	ka_theme_colors(appearance_program.appearance, colors);
	appearance_program_set(appearance_program.appearance, told, colors);

	/* The watch's, in the same way. */
	ka_theme_colors(watch->now.appearance, colors);
	appearance_watch_set(watch, watch->now.appearance, told, colors);
}

/*
 * Takes the colour of a role the compositor told (version 3), until done.
 * A role this library does not know is passed over.
 */
static void
appearance_color_told(
	void *data,
	struct kl_theme_v1 *theme,
	uint32_t role,
	uint32_t argb)
{
	struct kl_appearance *watch;

	/* A role of a later version is not this library's. */
	(void)theme;
	if (role >= KA_COLORS)
		return;

	/* The role's colour, and that it was told. */
	watch = data;
	watch->told.colors[role] = argb;
	watch->told_roles |= 1U << role;
}

/*
 * Takes the end of what the compositor told (version 3): the appearance, the
 * accent and the colours told become the program's and the watch's together,
 * the theme handed out follows once, and the program is called once when
 * anything of the watch's changed (not while the watch opens).
 */
static void
appearance_done_told(
	void *data,
	struct kl_theme_v1 *theme)
{
	struct kl_appearance *watch;
	uint32_t colors[KA_COLORS];
	unsigned role;

	/* The library's own colours of the appearance, under the ones told. */
	(void)theme;
	watch = data;
	ka_theme_colors(watch->told.appearance, colors);
	for (role = 0U; role < KA_COLORS; role++) {
		if ((watch->told_roles & (1U << role)) != 0U)
			colors[role] = watch->told.colors[role];
	}

	/* The next telling starts without colours. */
	watch->told_roles = 0U;

	/* All of it at once. */
	appearance_program_set(watch->told.appearance, watch->told.accent, colors);
	appearance_watch_set(watch, watch->told.appearance, watch->told.accent, colors);
}

/* Makes the program's appearance, accent and colours the ones told, and the theme handed out theirs, when any differs. */
static void
appearance_program_set(
	unsigned appearance,
	unsigned accent,
	const uint32_t *colors)
{
	int changed;

	/* The same as before leaves the theme as it is. */
	changed = appearance_state_set(&appearance_program, appearance, accent, colors);
	if (!changed)
		return;

	/* The theme it is handed. */
	keiui_theme_apply(appearance_program.appearance, appearance_program.accent, appearance_program.colors);
}

/* Makes a watch's appearance, accent and colours the ones told, and calls the program when any differs (not while the watch opens). */
static void
appearance_watch_set(
	struct kl_appearance *watch,
	unsigned appearance,
	unsigned accent,
	const uint32_t *colors)
{
	int changed;

	/* The same as before is no news. */
	changed = appearance_state_set(&watch->now, appearance, accent, colors);
	if (!changed)
		return;

	/* The program hears of a change. */
	if (watch->changed != NULL && !watch->opening)
		watch->changed(watch->data, watch->now.appearance);
}

/* Writes a state's appearance, accent and colours.  Returns 1 when any differed, 0 when all are as they were. */
static int
appearance_state_set(
	struct appearance_state *state,
	unsigned appearance,
	unsigned accent,
	const uint32_t *colors)
{
	int differs;

	/* Nothing differs. */
	differs = memcmp(state->colors, colors, sizeof(state->colors));
	if (state->appearance == appearance &&
	    state->accent == accent &&
	    differs == 0)
		return 0;

	/* The new values. */
	state->appearance = appearance;
	state->accent = accent;
	memcpy(state->colors, colors, sizeof(state->colors));

	/* Changed. */
	return 1;
}
