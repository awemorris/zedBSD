/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The appearance on a plain Wayland compositor of Linux.  The environment
 * says it: KEILAND_APPEARANCE is light or dark (light when it is missing),
 * KEILAND_ACCENT one of blue, purple, pink, red, orange, yellow, green and
 * graphite (blue when it is missing).  They are read once in the life of the
 * process, when one of the calls below is made first, and libkeiland's theme
 * is made to follow them.  A change is not told: a watch never calls back.
 */

#include "userland/desktop/libkeiland/ui/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Marks a parameter this layer has no use for. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The name of an accent in the environment and the accent it stands for. */
struct theme_accent_name {
	const char *name;
	unsigned accent;
};

/* A watch of the appearance on this layer: what was read, and never a change. */
struct kl_appearance {
	unsigned appearance;
};

/* The names KEILAND_ACCENT accepts, in the order of the accents; fixed. */
static const struct theme_accent_name theme_accent_names[] = {
	{ "blue", KL_ACCENT_BLUE },
	{ "purple", KL_ACCENT_PURPLE },
	{ "pink", KL_ACCENT_PINK },
	{ "red", KL_ACCENT_RED },
	{ "orange", KL_ACCENT_ORANGE },
	{ "yellow", KL_ACCENT_YELLOW },
	{ "green", KL_ACCENT_GREEN },
	{ "graphite", KL_ACCENT_GRAPHITE }
};

/* Makes theme_read run once in the life of the process, whichever thread calls first. */
static struct kl_once theme_once = KL_ONCE_INIT;

/* The appearance (KL_APPEARANCE_*) theme_read found; written once by theme_read, then only read. */
static unsigned theme_appearance = KL_APPEARANCE_LIGHT;

/* The accent (KL_ACCENT_*) theme_read found; written once by theme_read, then only read. */
static unsigned theme_accent = KL_ACCENT_BLUE;

static void theme_read(void);
static int theme_accent_named(const char *name, unsigned *accent);

/*
 * Watches the appearance: the layer reads it from the environment and has
 * no compositor to ask, so the watch holds what was read and changed is
 * never called.
 */
int
kl_appearance_open(
	struct wl_display *display,
	kl_appearance_fn changed,
	void *data,
	struct kl_appearance **appearance)
{
	struct kl_appearance *watch;

	UNUSED_PARAMETER(changed);
	UNUSED_PARAMETER(data);

	/* The caller finds no watch where none was made. */
	*appearance = NULL;

	/* A watch needs a display, as on a compositor. */
	if (display == NULL)
		return EINVAL;

	/* The environment, read now if it was not. */
	kl_once(&theme_once, theme_read);

	/* The watch. */
	watch = calloc(1U, sizeof(*watch));
	if (watch == NULL)
		return ENOMEM;

	/* The watch holds the appearance that was read, and the caller takes it. */
	watch->appearance = theme_appearance;
	*appearance = watch;

	/* Watched. */
	return 0;
}

/*
 * Reports the appearance a watch holds; for NULL, the one the environment
 * gave.
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	/* The environment, read now if it was not. */
	kl_once(&theme_once, theme_read);

	/* The process's appearance. */
	if (appearance == NULL)
		return theme_appearance;

	/* The watch's. */
	return appearance->appearance;
}

/*
 * Reports the accent the environment gave.
 */
unsigned
kl_accent_get(void)
{
	/* The environment, read now if it was not. */
	kl_once(&theme_once, theme_read);

	/* The accent. */
	return theme_accent;
}

/*
 * Stops watching.
 */
void
kl_appearance_close(
	struct kl_appearance *appearance)
{
	/* No watch. */
	if (appearance == NULL)
		return;

	/* Lets the watch go. */
	free(appearance);
}

/*
 * Reads KEILAND_APPEARANCE and KEILAND_ACCENT, says so on the standard error
 * for a value it does not know, and makes libkeiland's theme follow them.
 */
static void
theme_read(void)
{
	const char *appearance_text;
	const char *accent_text;
	int difference;
	int found;

	/* The appearance; a missing or empty one is light. */
	theme_appearance = KL_APPEARANCE_LIGHT;
	appearance_text = getenv("KEILAND_APPEARANCE");
	if (appearance_text != NULL && appearance_text[0] != '\0') {
		difference = strcmp(appearance_text, "dark");
		if (difference == 0) {
			theme_appearance = KL_APPEARANCE_DARK;
		} else {
			/* Not dark, and not light either: said once, and light is used. */
			difference = strcmp(appearance_text, "light");
			if (difference != 0) {
				fprintf(stderr, "keiland: appearance: KEILAND_APPEARANCE=%s is not valid: using light\n",
					appearance_text);
			}
		}
	}

	/* The accent; a missing or empty one is blue. */
	theme_accent = KL_ACCENT_BLUE;
	accent_text = getenv("KEILAND_ACCENT");
	if (accent_text != NULL && accent_text[0] != '\0') {
		found = theme_accent_named(accent_text, &theme_accent);
		if (found != 0) {
			theme_accent = KL_ACCENT_BLUE;
			fprintf(stderr, "keiland: appearance: KEILAND_ACCENT=%s is not valid: using blue\n",
				accent_text);
		}
	}

	/* libkeiland's theme of the appearance and the accent. */
	keiui_theme_set(theme_appearance, theme_accent);
}

/*
 * Finds the accent a name stands for.  Returns 0 with *accent set, or -1
 * for a name that is none of the eight.
 */
static int
theme_accent_named(
	const char *name,
	unsigned *accent)
{
	size_t index;
	int difference;

	/* Compares the name with each accent's, whole and in lower case. */
	for (index = 0U; index < sizeof(theme_accent_names) / sizeof(theme_accent_names[0]); index++) {
		difference = strcmp(name, theme_accent_names[index].name);
		if (difference == 0) {
			*accent = theme_accent_names[index].accent;
			return 0;
		}
	}

	/* None. */
	return -1;
}
