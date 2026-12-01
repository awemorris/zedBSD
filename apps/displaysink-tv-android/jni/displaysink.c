/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DisplaySink's body: the program's native thread opens the window and shows
 * it.  This first form paints the window one colour and does nothing else.
 */

#include "apps/displaysink-tv-android/jni/displaysink.h"

#include <android/log.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The colour of the window's ground, 0xRRGGBB. */
#define MAIN_BACKGROUND	0x181C20U

/* The tag the program's lines carry in the system's log. */
#define MAIN_LOG_TAG	"displaysink"

/* The program's state (large, and needed for the whole run). */
static struct ds main_state;

static void main_paint(struct ds *ds);

/*
 * Runs the program on M until the process ends.
 */
void
displaysink_main(void)
{
	struct kl_app_options app_options;
	struct kl_window_options window_options;
	struct kl_app_event event;
	struct ds *ds;
	struct timespec pause;
	int error;
	int status;
	int logged;

	/* The state of the one program. */
	ds = &main_state;
	memset(ds, 0, sizeof(*ds));

	/* The read-only data in place (the fonts); a package that holds none leaves the fonts missing. */
	error = android_places_unpack(keiland_android_activity());
	if (error != 0)
		__android_log_print(ANDROID_LOG_WARN, MAIN_LOG_TAG, "the program's data was not unpacked (%d)", error);

	/* The application, which names the folder of the program's own files. */
	memset(&app_options, 0, sizeof(app_options));
	app_options.application = "displaysink";
	ds->app = kl_app_open(&app_options);
	if (ds->app == NULL) {
		__android_log_print(ANDROID_LOG_ERROR, MAIN_LOG_TAG, "the application did not open (%d)", errno);
		return;
	}

	/* The window, in the full screen and without the keyboard. */
	memset(&window_options, 0, sizeof(window_options));
	window_options.title = "DisplaySink";
	window_options.present = KL_PRESENT_SHM;
	ds->window = kl_app_window_create(ds->app, &window_options);
	if (ds->window == NULL) {
		__android_log_print(ANDROID_LOG_ERROR, MAIN_LOG_TAG, "the window did not open (%d)", errno);
		return;
	}

	kl_window_set_fullscreen(ds->window, 1);
	kl_window_suppress_keyboard(ds->window, 1);
	kl_window_text_input(ds->window, 0);

	/* Shows the ground, and again whenever the window changes. */
	main_paint(ds);
	logged = 0;
	for (;;) {
		/* Waits for something to happen; a broken connection to the system is told once and waited out. */
		status = kl_app_dispatch(ds->app, 200);
		if (status < 0) {
			if (!logged)
				__android_log_print(ANDROID_LOG_ERROR, MAIN_LOG_TAG, "the application's dispatch failed");
			logged = 1;
			pause.tv_sec = 0;
			pause.tv_nsec = 100000000L;
			nanosleep(&pause, NULL);
		}

		/* Takes what happened. */
		while (kl_app_take(ds->app, &event)) {
			if (event.kind == KL_APP_WINDOW)
				main_paint(ds);
		}
	}
}

/* Paints the window one colour and shows it. */
static void
main_paint(
	struct ds *ds)
{
	uint32_t width;
	uint32_t height;
	size_t count;
	size_t index;
	uint32_t *pixels;

	/* The window's size. */
	kl_window_size(ds->window, &width, &height);
	if (width == 0U || height == 0U)
		return;

	/* The pixels of that size, made again when the size changed. */
	count = (size_t)width * (size_t)height;
	if (count > ds->pixel_capacity) {
		pixels = realloc(ds->pixels, count * sizeof(*pixels));
		if (pixels == NULL)
			return;
		ds->pixels = pixels;
		ds->pixel_capacity = count;
	}

	/* Paints every pixel. */
	for (index = 0;
	     index < count;
	     index++)
		ds->pixels[index] = 0xFF000000U | MAIN_BACKGROUND;

	/* Shows the picture. */
	(void)kl_window_present(ds->window, ds->pixels, width);
}
