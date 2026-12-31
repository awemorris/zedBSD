/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the ways to open a type of file (userland/desktop/open-with): the
 * lists' order, what the lists pass over, and the user's choice, set and
 * given back.  The desktop's settings are libkeiland's own files of the
 * application (settings-app.c), under a home of the test's.
 *
 *   keiland-open-with-host-test WORK_DIR
 *
 * HOME and XDG_CONFIG_HOME are under WORK_DIR, and the build's
 * KEILAND_SYSCONFDIR and KEILAND_BINDIR point there too.
 */

#include "userland/desktop/open-with/open-with.h"

#include "settings-private.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
};

static void check(const char *what, int holds);
static void write_file(const char *path, const char *text);
static int offer_is(const struct ow_way *way, const char *name, const char *command);

static int checks;
static int failures;

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	struct ow_way ways[OW_WAYS];
	struct ow_way way;
	struct ow_way read;
	char path[1024];
	char long_command[OW_COMMAND];
	int count;
	int error;

	if (argc != 2)
		return 2;

	/* The user's list: a way of its own, one the system names too, and lines an earlier Files wrote. */
	(void)snprintf(path, sizeof(path), "%s/config/keiland/open-with", argv[1]);
	write_file(path, "# a comment\n"
	    "application/x-test\tUser App\t/u %f\n"
	    "application/x-test\tShared\t/user-shared %f\n"
	    "# set by Files\n"
	    "application/x-test\tOld\t/old %f\n"
	    "broken line without tabs\n");
	(void)snprintf(path, sizeof(path), "%s/etc/keiland/open-with", argv[1]);
	write_file(path, "application/x-test,text/x-other\tShared\t/system-shared %f\n"
	    "application/x-*\tSystem App\t/s %f\n");

	/* The offers: the user's first, each name once, the built-in pager last. */
	count = ow_offers("application/x-test", ways, OW_WAYS);
	check("four offers", count == 4);
	check("user first", count > 0 && offer_is(&ways[0], "User App", "/u %f"));
	check("shared is the user's", count > 1 && offer_is(&ways[1], "Shared", "/user-shared %f"));
	check("system next", count > 2 && offer_is(&ways[2], "System App", "/s %f"));
	check("pager last", count > 3 && offer_is(&ways[3], "Terminal (less)", "@terminal less %f"));

	/* A built-in application that is installed, then the pager. */
	(void)snprintf(path, sizeof(path), "%s/bin/pdfviewer %%f", argv[1]);
	count = ow_offers("application/pdf", ways, OW_WAYS);
	check("pdf has two", count == 2);
	check("pdf viewer first", count > 0 && offer_is(&ways[0], "PDF Viewer", path));

	/* A WAVE song opens in Music. */
	(void)snprintf(path, sizeof(path), "%s/bin/music %%f", argv[1]);
	count = ow_offers("audio/wav", ways, OW_WAYS);
	check("wav has two", count == 2);
	check("music first", count > 0 && offer_is(&ways[0], "Music", path));

	/* And an MP3 one. */
	count = ow_offers("audio/mpeg", ways, OW_WAYS);
	check("mpeg has two", count == 2);
	check("music first for mpeg", count > 0 && offer_is(&ways[0], "Music", path));

	/* And a FLAC one. */
	count = ow_offers("audio/flac", ways, OW_WAYS);
	check("flac has two", count == 2);
	check("music first for flac", count > 0 && offer_is(&ways[0], "Music", path));

	/* A short list keeps to its room. */
	count = ow_offers("application/x-test", ways, 2);
	check("capacity", count == 2);

	/* No choice yet. */
	error = ow_choice("application/x-test", &read);
	check("no choice", error != 0);

	/* A choice comes back as it was set, and does not join the offers. */
	(void)snprintf(way.name, sizeof(way.name), "%s", "Mine");
	(void)snprintf(way.command, sizeof(way.command), "%s", "/mine --open %f");
	error = ow_choose("application/x-test", &way);
	check("choose", error == 0);
	error = ow_choice("application/x-test", &read);
	check("chosen read", error == 0 && offer_is(&read, "Mine", "/mine --open %f"));
	count = ow_offers("application/x-test", ways, OW_WAYS);
	check("choice not offered", count == 4);
	error = ow_choice("application/x-other", &read);
	check("another type has none", error != 0);

	/* A command the setting cannot hold is refused and the choice stays. */
	memset(long_command, 'x', sizeof(long_command) - 1U);
	long_command[300] = '\0';
	(void)snprintf(way.command, sizeof(way.command), "%s", long_command);
	error = ow_choose("application/x-test", &way);
	check("long refused", error == EINVAL);
	error = ow_choice("application/x-test", &read);
	check("long kept the old", error == 0 && offer_is(&read, "Mine", "/mine --open %f"));

	/* Back to the default: no choice, and no line left. */
	error = ow_choose("application/x-test", NULL);
	check("reset", error == 0);
	error = ow_choice("application/x-test", &read);
	check("reset read", error != 0);
	error = ow_choose("application/x-never", NULL);
	check("reset of nothing", error == 0);

	/* A value without its tab is no choice. */
	(void)snprintf(path, sizeof(path), "%s/home/.config/keiland/files.conf", argv[1]);
	write_file(path, "open-with.text/plain=nothing to split\n");
	error = ow_choice("text/plain", &read);
	check("broken value is no choice", error != 0);

	/* A name is added once, and no more than the room holds. */
	count = 0;
	ow_add(ways, 2, &count, "A", "a");
	ow_add(ways, 2, &count, "A", "b");
	ow_add(ways, 2, &count, "B", "b");
	ow_add(ways, 2, &count, "C", "c");
	check("add", count == 2 && offer_is(&ways[0], "A", "a") && offer_is(&ways[1], "B", "b"));

	/* The verdict. */
	printf("%d checks, %d failed\n", checks, failures);
	if (failures != 0)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Counts a check and says one that fails. */
static void
check(
	const char *what,
	int holds)
{
	checks++;
	if (holds)
		return;
	failures++;
	printf("FAIL %s\n", what);
}

/* Writes a file anew (its folder is there). */
static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL) {
		printf("FAIL cannot write %s\n", path);
		exit(1);
	}
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Tells whether a way has a name and a command. */
static int
offer_is(
	const struct ow_way *way,
	const char *name,
	const char *command)
{
	if (strcmp(way->name, name) != 0)
		return 0;
	if (strcmp(way->command, command) != 0)
		return 0;
	return 1;
}

/* --- libkeiland's settings, over the application's file --- */

struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *app)
{
	struct kl_settings *settings;

	(void)display;
	settings = calloc(1, sizeof(*settings));
	if (settings == NULL)
		return NULL;
	settings_cache_init(&settings->cache);
	if (settings_app_open(&settings->app, app, getenv("HOME")) == 0)
		settings_app_load(&settings->app, &settings->cache);
	settings_cache_settle(&settings->cache);
	return settings;
}

void
kl_settings_close(
	struct kl_settings *settings)
{
	free(settings);
}

int
kl_settings_get(
	const struct kl_settings *settings,
	const char *key,
	char *value,
	size_t size,
	unsigned *flags)
{
	return settings_cache_get(&settings->cache, key, value, size, flags);
}

int
kl_settings_set(
	struct kl_settings *settings,
	const char *key,
	const char *value,
	uint32_t *request)
{
	const struct kl_settings_key *found;
	int error;

	(void)request;
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	error = kl_settings_key_check(found, value);
	if (error != 0)
		return error;
	return settings_app_write(&settings->app, key, value);
}

int
kl_settings_reset(
	struct kl_settings *settings,
	const char *key,
	uint32_t *request)
{
	(void)request;
	if (kl_settings_key_find(key) == NULL)
		return ENOENT;
	return settings_app_write(&settings->app, key, NULL);
}
