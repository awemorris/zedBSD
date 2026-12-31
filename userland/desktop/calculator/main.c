/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calculator: Keiland's calculator.  It opens the application, its text,
 * language and settings, and its one window, and gives each event to the
 * window until it closes.
 */

#include "window.h"

#include "userland/desktop/paths.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int main_open(struct calc_app *app);
static void main_close(struct calc_app *app);
static int main_run(struct calc_app *app);
static void main_event(struct calc_app *app, const struct kl_app_event *event);
static void main_language_changed(void *data, const char *language);

/*
 * Shows the calculator until its window closes.  It takes no arguments.
 */
int
main(
	int argc,
	char **argv)
{
	static struct calc_app app;
	int status;
	int error;

	/* The command line holds nothing the program reads. */
	(void)argv;
	if (argc > 1) {
		fprintf(stderr, "usage: calculator\n");
		return 2;
	}

	/* The application, its fonts and its settings. */
	error = main_open(&app);
	if (error != 0) {
		main_close(&app);
		return 1;
	}

	/* The one window. */
	error = calc_window_open(&app);
	if (error != 0) {
		fprintf(stderr, "calculator: the window could not be opened: %s\n", strerror(error));
		main_close(&app);
		return 1;
	}

	/* The events, until the window is closed or the display lost. */
	status = main_run(&app);
	main_close(&app);

	/* Succeeded unless the display was lost. */
	return status;
}

/* Opens the application, the fonts, the language and the settings. */
static int
main_open(
	struct calc_app *app)
{
	struct kl_app_options options;
	int error;

	/* The application under its name. */
	memset(&options, 0, sizeof(options));
	options.application = "calculator";
	app->app = kl_app_open(&options);
	if (app->app == NULL) {
		fprintf(stderr, "calculator: the display could not be opened\n");
		return EIO;
	}

	/* The fonts the words and the numbers are drawn with. */
	error = kl_text_open(&app->text, KEILAND_DATADIR "/fonts/keiland.ttf", KEILAND_DATADIR "/fonts/keiland-fallback.ttf");
	if (error != 0) {
		fprintf(stderr, "calculator: the fonts could not be read: %s\n", strerror(error));
		return error;
	}

	/* The words in the display language, and drawn again when it changes. */
	app->desktop = kl_settings_open(kl_app_display(app->app), NULL);
	if (app->desktop != NULL)
		(void)kl_tr_follow(app->desktop, "calculator", main_language_changed, app);

	/* The program's own choices; without them they start as usual. */
	app->own = kl_settings_open(NULL, "calculator");

	/* Succeeded. */
	return 0;
}

/* Closes what main_open and calc_window_open opened. */
static void
main_close(
	struct calc_app *app)
{
	/* The window first, which draws with the rest; then the program's choices. */
	calc_window_close(app);
	if (app->own != NULL)
		kl_settings_close(app->own);

	/* The desktop's settings, where they are watched. */
	if (app->desktop != NULL)
		kl_settings_close(app->desktop);

	/* The fonts, then the application they are drawn in. */
	kl_text_close(&app->text);
	if (app->app != NULL)
		kl_app_close(app->app);
}

/* Gives events to the window until it closes.  Returns the program's status. */
static int
main_run(
	struct calc_app *app)
{
	struct kl_app_event event;
	int timeout;
	int ended;
	int taken;
	int error;

	/* One frame, then the events that came. */
	for (;;) {
		ended = calc_window_ended(app);
		if (ended != 0)
			break;

		/* Draws what changed. */
		calc_window_draw(app);

		/* A broken connection to the display leaves nothing to show. */
		timeout = calc_window_wait(app);
		error = kl_app_dispatch(app->app, timeout);
		if (error != 0)
			return 1;

		/* Every event that waits. */
		for (;;) {
			taken = kl_app_take(app->app, &event);
			if (taken == 0)
				break;

			/* The window's part of it. */
			main_event(app, &event);
		}

		/* The desktop's settings: a new language comes to main_language_changed. */
		if (app->desktop != NULL)
			(void)kl_settings_dispatch(app->desktop);
	}

	/* Succeeded: the window was closed. */
	return 0;
}

/* One event of the application. */
static void
main_event(
	struct calc_app *app,
	const struct kl_app_event *event)
{
	switch (event->kind) {
	case KL_APP_WINDOW:
		calc_window_event(app, &event->input);
		break;
	case KL_APP_THEME:
		calc_window_mark(app, 0);
		break;
	default:
		break;
	}
}

/* Draws the window again in the new language. */
static void
main_language_changed(
	void *data,
	const char *language)
{
	(void)language;
	calc_window_mark((struct calc_app *)data, 1);
}
