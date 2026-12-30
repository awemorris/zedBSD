/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A desktop for calendarsync without one, for
 * tests/calendarsync-background-host-test.sh: the connection, the settings
 * and the notifications answer as a running session would.  The setting
 * calendar.background starts as CS_TEST_BACKGROUND says, and each write of
 * it and each notification (with the time it came, in seconds) is a line
 * appended to the file CS_TEST_DESKTOP names (no words of a notification are
 * written).
 */

#include <keiland/keiland_settings.h>
#include <keiland/keiland_system.h>
#include <keiland/keiland_tr.h>
#include <wayland-client.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The handles given out; only their addresses are used. */
static char stub_display;
static char stub_system;
static char stub_settings;

/* The background setting: -1 until first asked for. */
static int stub_background = -1;

/* The pipe whose read end stands for the connection; nothing is ever written. */
static int stub_pipe[2] = { -1, -1 };

/* The request numbers of the notifications. */
static uint32_t stub_request;

static void stub_record(const char *line);

struct wl_display *
wl_display_connect(
	const char *name)
{
	int status;

	(void)name;
	if (stub_pipe[0] < 0) {
		status = pipe(stub_pipe);
		if (status != 0)
			return NULL;
	}
	return (struct wl_display *)&stub_display;
}

void
wl_display_disconnect(
	struct wl_display *display)
{
	(void)display;
}

int
wl_display_get_fd(
	struct wl_display *display)
{
	(void)display;
	return stub_pipe[0];
}

int
wl_display_flush(
	struct wl_display *display)
{
	(void)display;
	return 0;
}

int
wl_display_dispatch_pending(
	struct wl_display *display)
{
	(void)display;
	return 0;
}

int
wl_display_dispatch(
	struct wl_display *display)
{
	(void)display;
	return 0;
}

int
wl_display_roundtrip(
	struct wl_display *display)
{
	(void)display;
	return 0;
}

struct kl_system *
kl_system_open(
	struct wl_display *display)
{
	(void)display;
	return (struct kl_system *)&stub_system;
}

void
kl_system_close(
	struct kl_system *system)
{
	(void)system;
}

int
kl_system_dispatch(
	struct kl_system *system,
	unsigned *changed)
{
	(void)system;
	if (changed != NULL)
		*changed = 0U;
	return 0;
}

void
kl_system_network_get_state(
	const struct kl_system *system,
	struct kl_network_state *state)
{
	(void)system;
	memset(state, 0, sizeof(*state));
	state->connected = 1U;
}

void
kl_system_power_get_state(
	const struct kl_system *system,
	struct kl_power_state *state)
{
	(void)system;
	memset(state, 0, sizeof(*state));
	state->source = KL_POWER_SOURCE_AC;
	state->percent = 100;
}

int
kl_system_notify(
	struct kl_system *system,
	const struct kl_notification *notification,
	uint32_t *request)
{
	char line[64];

	(void)system;
	(void)notification;
	if (request != NULL)
		*request = ++stub_request;
	(void)snprintf(line, sizeof(line), "notify %lld", (long long)time(NULL));
	stub_record(line);
	return 0;
}

int
kl_system_notify_lock(
	struct kl_system *system,
	const struct kl_notification *notification,
	const char *lock_text,
	uint32_t *request)
{
	int error;

	(void)lock_text;
	error = kl_system_notify(system, notification, request);
	return error;
}

int
kl_system_take_notify_event(
	struct kl_system *system,
	struct kl_notify_event *event)
{
	(void)system;
	(void)event;
	return 0;
}

struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *app)
{
	(void)app;
	if (display == NULL)
		return NULL;
	return (struct kl_settings *)&stub_settings;
}

void
kl_settings_close(
	struct kl_settings *settings)
{
	(void)settings;
}

int
kl_settings_dispatch(
	struct kl_settings *settings)
{
	(void)settings;
	return 0;
}

int
kl_settings_get_int(
	const struct kl_settings *settings,
	const char *key,
	int fallback)
{
	const char *start;
	int status;

	(void)settings;
	status = strcmp(key, "calendar.background");
	if (status != 0)
		return fallback;
	if (stub_background < 0) {
		start = getenv("CS_TEST_BACKGROUND");
		stub_background = 0;
		if (start != NULL && start[0] == '1')
			stub_background = 1;
	}
	return stub_background;
}

int
kl_settings_set_int(
	struct kl_settings *settings,
	const char *key,
	int value,
	uint32_t *request)
{
	int status;

	(void)settings;
	(void)request;
	status = strcmp(key, "calendar.background");
	if (status != 0)
		return ENOTSUP;
	stub_background = value;
	if (value == 0)
		stub_record("set 0");
	else
		stub_record("set 1");
	return 0;
}

const char *
kl_tr(
	const char *english)
{
	return english;
}

const char *
kl_trn(
	const char *singular,
	const char *plural,
	unsigned long count)
{
	if (count == 1UL)
		return singular;
	return plural;
}

int
kl_tr_format(
	char *out,
	size_t size,
	const char *pattern,
	...)
{
	(void)pattern;
	if (size > 0U)
		out[0] = '\0';
	return 0;
}

int
kl_tr_follow(
	struct kl_settings *settings,
	const char *domain,
	kl_tr_changed_fn changed,
	void *data)
{
	(void)settings;
	(void)domain;
	(void)changed;
	(void)data;
	return 0;
}

/* Appends one line to the file the test reads. */
static void
stub_record(
	const char *line)
{
	const char *path;
	FILE *file;

	path = getenv("CS_TEST_DESKTOP");
	if (path == NULL)
		return;
	file = fopen(path, "a");
	if (file == NULL)
		return;
	(void)fprintf(file, "%s\n", line);
	(void)fclose(file);
}
