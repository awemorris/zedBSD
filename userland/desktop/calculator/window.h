/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculator's program and its one window.
 */

#ifndef CALCULATOR_WINDOW_H
#define CALCULATOR_WINDOW_H

#include <keiland/keiland.h>

struct calc_window;

/* The program: its application, text and settings, and its one window. */
struct calc_app {
	struct kl_app *app;
	struct kl_text text;
	struct kl_settings *desktop;	/* The language's watch, or NULL. */
	struct kl_settings *own;	/* The program's own choices, or NULL. */
	struct calc_window *window;
};

/* Opens the window.  Returns 0 or an errno value. */
int calc_window_open(struct calc_app *app);
void calc_window_close(struct calc_app *app);

/* Takes one input of the window; draws it when it changed; and tells how long it may wait (ms, -1 for ever). */
void calc_window_event(struct calc_app *app, const struct kl_window_event *event);
void calc_window_draw(struct calc_app *app);
int calc_window_wait(const struct calc_app *app);

/* Draws everything again: the theme changed, or with words the language. */
void calc_window_mark(struct calc_app *app, int words);

/* Tells whether the window was asked to close. */
int calc_window_ended(const struct calc_app *app);

#endif
