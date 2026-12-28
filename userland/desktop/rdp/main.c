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
	static struct rdp_app app;
	static struct rdp_options options;
	int error;
	int status;

	error = rdp_parse_args(argc, argv, &options);
	if (error != 0)
		return 1;

	if (options.password_stdin) {
		error = rdp_read_password(STDIN_FILENO, options.target.password, sizeof(options.target.password));
		if (error != 0) {
			fprintf(stderr, "rdp: the password on standard input could not be read: %s\n", strerror(error));
			return 1;
		}
	}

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
	OPENSSL_cleanse(options.target.password, sizeof(options.target.password));
	if (error != 0) {
		fprintf(stderr, "rdp: the window could not be opened: %s\n", strerror(error));
		main_close(&app);
		return 1;
	}

	status = main_run(&app);
	main_close(&app);
	return status;
}

/* Opens the application, the fonts, the language and the folder of the program's files. */
static int
main_open(
	struct rdp_app *app)
{
	struct kl_app_options options;
	int error;

	memset(&options, 0, sizeof(options));
	options.application = "rdp";
	app->app = kl_app_open(&options);
	if (app->app == NULL) {
		fprintf(stderr, "rdp: the display could not be opened\n");
		return EIO;
	}

	error = kl_text_open(&app->text, KEILAND_DATADIR "/fonts/keiland.ttf", KEILAND_DATADIR "/fonts/keiland-fallback.ttf");
	if (error != 0)
		fprintf(stderr, "rdp: the fonts could not be read\n");

	/* The words in the display language, and drawn again when it changes. */
	app->settings = kl_settings_open(kl_app_display(app->app), NULL);
	if (app->settings != NULL)
		(void)kl_tr_follow(app->settings, "rdp", main_language_changed, app);

	/* Without a folder no certificate can be remembered, and each connection says so. */
	error = rdp_store_folder(app->folder, sizeof(app->folder));
	if (error != 0)
		app->folder[0] = '\0';

	return 0;
}

/* Closes what main_open opened. */
static void
main_close(
	struct rdp_app *app)
{
	rdp_hosts_window_close(app);
	if (app->settings != NULL)
		kl_settings_close(app->settings);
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
			if (now >= deadline) {
				main_abandon(app);
				_exit(0);
			}
			timeout = (int)(deadline - now);
		}

		/* A broken connection to the display leaves nothing to show. */
		error = kl_app_dispatch(app->app, timeout);
		if (error != 0) {
			main_abandon(app);
			_exit(1);
		}
		for (;;) {
			taken = kl_app_take(app->app, &event);
			if (!taken)
				break;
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

	switch (event->kind) {
	case KL_APP_WINDOW:
		hosts = rdp_hosts_window_of(app, event->window);
		if (hosts != NULL) {
			rdp_hosts_window_event(hosts, &event->input);
			break;
		}
		window = rdp_session_window_of(app, event->window);
		if (window != NULL)
			rdp_session_window_event(window, &event->input);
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

	(void)language;
	app = (struct rdp_app *)data;
	rdp_hosts_window_mark(app);
	rdp_session_windows_mark(app);
}

/* The monotonic clock in milliseconds. */
static uint64_t
main_now_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0U;
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}
