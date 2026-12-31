/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Remote Desktop program: it reads the command line, opens the
 * application, its text and language, a connection window for the target or,
 * without one, the window of the saved connections, and gives each event to
 * the window it belongs to until the last closes.
 */

#include "app.h"
#include "args.h"

#include "userland/desktop/paths.h"

#include <crypto/crypto.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* How long the program waits for its sessions to end after the last window closed. */
#define MAIN_END_WAIT_MS	3000

/* Marks a parameter a callback's shape gives and the program has no use for. */
#define UNUSED_PARAMETER(name)	((void)(name))

static int main_open(struct rdp_app *app);
static void main_close(struct rdp_app *app);
static int main_run(struct rdp_app *app);
static void main_abandon(struct rdp_app *app);
static void main_event(struct rdp_app *app, const struct kl_app_event *event);
static void main_language_changed(void *data, const char *language);
static uint64_t main_now_ms(void);

/*
 * Connects to the target of the command line in a window, or without one
 * shows the saved connections.
 */
int
main(
	int argc,
	char **argv)
{
	/* The program's state, for as long as the program runs; its windows point into it. */
	static struct rdp_app app;
	/* What the command line asked for; its password is erased once a window has it. */
	static struct rdp_options options;
	int error;
	int status;

	/* A command line that is not understood has been reported. */
	error = rdp_parse_args(argc, argv, &options);
	if (error != 0)
		return 1;

	/* Takes the password from standard input when asked to. */
	if (options.password_stdin) {
		error = rdp_read_password(STDIN_FILENO, options.target.password, sizeof(options.target.password));
		if (error != 0) {
			fprintf(stderr, "rdp: the password on standard input could not be read: %s\n", strerror(error));
			return 1;
		}
	}

	/* Opens the display and what the windows share. */
	error = main_open(&app);
	if (error != 0) {
		OPENSSL_cleanse(options.target.password, sizeof(options.target.password));
		return 1;
	}

	/* The target's connection, or the saved connections to choose from. */
	if (options.have_target)
		error = rdp_session_window_open(&app, &options.target);
	else
		error = rdp_hosts_window_open(&app);

	/* The window has its own copy of the password. */
	OPENSSL_cleanse(options.target.password, sizeof(options.target.password));
	if (error != 0) {
		fprintf(stderr, "rdp: the window could not be opened: %s\n", strerror(error));
		main_close(&app);
		return 1;
	}

	/* Runs the windows until the last one closes. */
	status = main_run(&app);
	main_close(&app);

	/* The exit status main_run gave. */
	return status;
}

/* Opens the application, the fonts, the language and the folder of the program's files. */
static int
main_open(
	struct rdp_app *app)
{
	struct kl_app_options options;
	struct wl_display *display;
	int error;

	/* Opens the application, whose display the windows are on. */
	memset(&options, 0, sizeof(options));
	options.application = "rdp";
	app->app = kl_app_open(&options);
	if (app->app == NULL) {
		fprintf(stderr, "rdp: the display could not be opened\n");
		return EIO;
	}

	/* The fonts; without them the windows show no words. */
	error = kl_text_open(&app->text, KEILAND_DATADIR "/fonts/keiland.ttf", KEILAND_DATADIR "/fonts/keiland-fallback.ttf");
	if (error != 0)
		fprintf(stderr, "rdp: the fonts could not be read\n");

	/* The words in the display language, and drawn again when it changes. */
	display = kl_app_display(app->app);
	app->settings = kl_settings_open(display, NULL);
	if (app->settings != NULL)
		(void)kl_tr_follow(app->settings, "rdp", main_language_changed, app);

	/* Without a folder no certificate can be remembered, and each connection says so. */
	error = rdp_store_folder(app->folder, sizeof(app->folder));
	if (error != 0)
		app->folder[0] = '\0';

	/* Succeeded: windows can be opened. */
	return 0;
}

/* Closes what main_open opened. */
static void
main_close(
	struct rdp_app *app)
{
	/* The saved connections' window first: it may still hold a password. */
	rdp_hosts_window_close(app);

	/* The language's watch, when there is one. */
	if (app->settings != NULL)
		kl_settings_close(app->settings);

	/* The fonts, then the application they were drawn through. */
	kl_text_close(&app->text);
	kl_app_close(app->app);
}

/*
 * Gives events to the windows until no window and no connection is left.  Once
 * every window is closed, a session that does not end in time is left to the
 * process's end (a name being looked up cannot be stopped).
 */
static int
main_run(
	struct rdp_app *app)
{
	struct kl_app_event event;
	uint64_t deadline;
	uint64_t now;
	unsigned records;
	unsigned open;
	int timeout;
	int taken;
	int error;

	/* No end is being waited for yet. */
	deadline = 0U;
	for (;;) {
		/* The saved connections first: it may open a connection window. */
		rdp_hosts_window_draw(app);
		rdp_session_windows_draw(app);
		records = rdp_session_windows_count(app, &open);
		if (records == 0U && app->hosts == NULL)
			return 0;

		/* With no window open, the sessions' ends are waited for a while. */
		timeout = -1;
		if (app->hosts != NULL) {
			timeout = rdp_hosts_window_wait(app);
		} else if (open == 0U) {
			now = main_now_ms();
			if (deadline == 0U)
				deadline = now + MAIN_END_WAIT_MS;

			/* The sessions that have not ended are left to the process's end. */
			if (now >= deadline) {
				main_abandon(app);
				_exit(0);
			}

			/* Waits for the rest of that time at most. */
			timeout = (int)(deadline - now);
		}

		/* A broken connection to the display leaves nothing to show. */
		error = kl_app_dispatch(app->app, timeout);
		if (error != 0) {
			main_abandon(app);
			_exit(1);
		}

		/* Takes every event that came in. */
		for (;;) {
			taken = kl_app_take(app->app, &event);
			if (!taken)
				break;

			/* Gives it to its window. */
			main_event(app, &event);
		}

		/* The desktop's settings: a new language comes to main_language_changed. */
		if (app->settings != NULL)
			(void)kl_settings_dispatch(app->settings);
	}
}

/* Erases every password before the program ends at once. */
static void
main_abandon(
	struct rdp_app *app)
{
	rdp_hosts_window_abandon(app);
	rdp_session_windows_abandon(app);
}

/* One event of the application, to the window it belongs to. */
static void
main_event(
	struct rdp_app *app,
	const struct kl_app_event *event)
{
	struct rdp_session_window *window;
	struct rdp_hosts_window *hosts;

	/* What the event is decides who gets it. */
	switch (event->kind) {
	case KL_APP_WINDOW:
		/* The saved connections' window, else a connection's. */
		hosts = rdp_hosts_window_of(app, event->window);
		if (hosts != NULL) {
			rdp_hosts_window_event(hosts, &event->input);
			break;
		}

		/* A connection window takes its input. */
		window = rdp_session_window_of(app, event->window);
		if (window != NULL)
			rdp_session_window_event(window, &event->input);

		/* A window of no record drops it. */
		break;
	case KL_APP_POST:
		rdp_session_window_post(app, event->code, event->data);
		break;
	case KL_APP_THEME:
		rdp_hosts_window_mark(app);
		rdp_session_windows_mark(app);
		break;
	default:
		break;
	}
}

/* Draws every window again in the new language. */
static void
main_language_changed(
	void *data,
	const char *language)
{
	struct rdp_app *app;

	UNUSED_PARAMETER(language);
	app = (struct rdp_app *)data;

	/* Every window shows words. */
	rdp_hosts_window_mark(app);
	rdp_session_windows_mark(app);
}

/* The monotonic clock in milliseconds. */
static uint64_t
main_now_ms(void)
{
	struct timespec now;
	int error;

	/* A clock that cannot be read counts as zero. */
	error = clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0)
		return 0U;

	/* Seconds and nanoseconds in milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}
