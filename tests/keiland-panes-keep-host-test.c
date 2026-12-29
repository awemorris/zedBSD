/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for userland/desktop/panes/panes-keep.c and the desktop pane
 * settings keys in userland/desktop/settings-keys/settings-keys.c.
 *
 * Uses libkeiland's real settings-cache.c and settings-app.c with a minimal
 * Wayland-free kl_settings_* adapter that honors HOME strictly (without
 * falling back to getpwuid) so missing-HOME and unwritable-directory cases
 * never touch the real home directory.
 */

#include "userland/desktop/panes/panes.h"
#include "userland/desktop/libkeiland/settings-private.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Marks a parameter unused by the Wayland-free settings adapter. */
#define UNUSED_PARAMETER(name) ((void)(name))

/*
 * Wayland-free host kl_settings instance backed by settings-cache.c and
 * settings-app.c.
 */
struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
	uint32_t next_request;
};

/* Tracks total checks and failures across all test cases. */
static unsigned test_checks;
static unsigned test_failures;

/* Optional override causing kl_settings_get_int to return an out-of-range test value. */
static int test_override_active;
static int test_override_value;

static void check(const char *name, int condition);
static int write_text_file(const char *path, const char *content);
static int read_text_file(const char *path, char *buffer, size_t capacity);
static void make_conf_path(const char *home, const char *app, char *path, size_t capacity);
static void test_settings_table(void);
static void test_roundtrip_and_reset(const char *base_home);
static void test_corrupt_and_bounds(const char *base_home);
static void test_unwritable_dir(const char *base_home);
static void test_missing_home(void);
static void test_delayed_save(const char *base_home);

/*
 * Opens the Wayland-free host settings store for app under HOME.
 */
struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *app)
{
	struct kl_settings *settings;
	const char *home;
	int error;

	UNUSED_PARAMETER(display);

	/* Allocates the settings structure. */
	settings = calloc(1, sizeof(*settings));
	if (settings == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Initializes the cache and loads the app file only when HOME is absolute. */
	settings_cache_init(&settings->cache);
	settings->next_request = 1U;
	home = getenv("HOME");
	if (app != NULL && home != NULL && home[0] == '/') {
		error = settings_app_open(&settings->app, app, home);
		if (error == 0)
			settings_app_load(&settings->app, &settings->cache);
	}
	settings_cache_settle(&settings->cache);

	/* Succeeded: host settings opened. */
	return settings;
}

/*
 * Closes the host settings store.
 */
void
kl_settings_close(
	struct kl_settings *settings)
{
	/* Frees the record. */
	free(settings);
}

/*
 * Copies a key's value from the host settings cache.
 */
int
kl_settings_get(
	const struct kl_settings *settings,
	const char *key,
	char *value,
	size_t size,
	unsigned *flags)
{
	const struct kl_settings_key *found;
	int error;

	/* Verifies key existence and app store availability. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	if (found->resolver == KL_SETTINGS_RESOLVER_APP && !settings->app.used)
		return ENOTSUP;

	/* Reads from cache. */
	error = settings_cache_get(&settings->cache, key, value, size, flags);
	if (error != 0)
		return error;

	/* Succeeded: copied key value. */
	return 0;
}

/*
 * Returns a key's integer value or fallback (with optional out-of-range test override).
 */
int
kl_settings_get_int(
	const struct kl_settings *settings,
	const char *key,
	int fallback)
{
	const struct kl_settings_key *found;
	char value[KL_SETTINGS_VALUE_MAX];
	int number;
	int error;

	/* Returns the injected value when testing pn_keep_load's own 0..2000 guard. */
	if (test_override_active)
		return test_override_value;

	/* Looks up the string value and parses it via the table row's range. */
	error = kl_settings_get(settings, key, value, sizeof(value), NULL);
	if (error != 0)
		return fallback;
	found = kl_settings_key_find(key);
	if (found == NULL)
		return fallback;
	error = kl_settings_key_number(found, value, &number);
	if (error != 0)
		return fallback;

	/* Succeeded: reports the parsed integer. */
	return number;
}

/*
 * Sets one key in the host settings store and writes the application's file.
 */
int
kl_settings_set(
	struct kl_settings *settings,
	const char *key,
	const char *value,
	uint32_t *request)
{
	const struct kl_settings_key *found;
	int error;

	/* Validates key existence, permissions, and value range. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	if ((found->flags & KL_SETTINGS_KEY_READ_ONLY) != 0U)
		return EPERM;
	error = kl_settings_key_check(found, value);
	if (error != 0)
		return error;

	/* Writes application keys to disk when an app store is open. */
	if (found->resolver == KL_SETTINGS_RESOLVER_APP) {
		if (!settings->app.used)
			return ENOTSUP;
		error = settings_app_write(&settings->app, key, value);
		if (error != 0)
			return error;
	}

	/* Updates the in-memory cache and finishes the request. */
	settings_cache_set(&settings->cache, key, value, 0U, 1U);
	if (request != NULL)
		*request = settings->next_request;
	settings->next_request++;

	/* Succeeded: setting saved. */
	return 0;
}

/*
 * Sets an integer key via kl_settings_set.
 */
int
kl_settings_set_int(
	struct kl_settings *settings,
	const char *key,
	int value,
	uint32_t *request)
{
	char text[16];
	int error;

	/* Formats the integer and delegates to kl_settings_set. */
	(void)snprintf(text, sizeof(text), "%d", value);
	error = kl_settings_set(settings, key, text, request);
	if (error != 0)
		return error;

	/* Succeeded: integer setting saved. */
	return 0;
}

/*
 * Resets a key to its default and removes its line from the application's file.
 */
int
kl_settings_reset(
	struct kl_settings *settings,
	const char *key,
	uint32_t *request)
{
	const struct kl_settings_key *found;
	char fallback[16];
	int error;

	/* Validates key existence and permissions. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	if ((found->flags & KL_SETTINGS_KEY_READ_ONLY) != 0U)
		return EPERM;

	/* Removes the key line from the app file when open. */
	if (found->resolver == KL_SETTINGS_RESOLVER_APP) {
		if (!settings->app.used)
			return ENOTSUP;
		error = settings_app_write(&settings->app, key, NULL);
		if (error != 0)
			return error;
	}

	/* Restores default value in cache. */
	(void)snprintf(fallback, sizeof(fallback), "%d", found->fallback);
	settings_cache_set(&settings->cache, key, fallback, KL_SETTINGS_DEFAULT, 1U);
	if (request != NULL)
		*request = settings->next_request;
	settings->next_request++;

	/* Succeeded: key reset. */
	return 0;
}

/*
 * No-op UI and canvas stubs so panes.c links without libkeiland/ui in this
 * persistence-only host test.
 */
void
kl_ui_damage(
	struct kl_ui *ui,
	const struct kl_rect *rect)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(rect);
}

int
kl_ui_pointer_leave(
	struct kl_ui *ui)
{
	UNUSED_PARAMETER(ui);
	return 0;
}

int
kl_ui_pointer_motion(
	struct kl_ui *ui,
	double x,
	double y)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(x);
	UNUSED_PARAMETER(y);
	return 0;
}

int
kl_ui_touch_cancel(
	struct kl_ui *ui,
	uint64_t now_us)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(now_us);
	return 0;
}

int
kl_ui_has_focus(
	const struct kl_ui *ui,
	uint32_t id,
	uint32_t index)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(index);
	return 0;
}

void
kl_ui_clear_focus(
	struct kl_ui *ui)
{
	UNUSED_PARAMETER(ui);
}

void
kl_canvas_clip_push(
	struct kl_canvas *canvas,
	const struct kl_rect *rect)
{
	UNUSED_PARAMETER(canvas);
	UNUSED_PARAMETER(rect);
}

void
kl_canvas_clip_pop(
	struct kl_canvas *canvas)
{
	UNUSED_PARAMETER(canvas);
}

void
kl_canvas_round(
	struct kl_canvas *canvas,
	float x,
	float y,
	float width,
	float height,
	float radius,
	kl_color color)
{
	UNUSED_PARAMETER(canvas);
	UNUSED_PARAMETER(x);
	UNUSED_PARAMETER(y);
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);
	UNUSED_PARAMETER(radius);
	UNUSED_PARAMETER(color);
}

void
kl_canvas_round_border(
	struct kl_canvas *canvas,
	float x,
	float y,
	float width,
	float height,
	float radius,
	float thickness,
	kl_color color)
{
	UNUSED_PARAMETER(canvas);
	UNUSED_PARAMETER(x);
	UNUSED_PARAMETER(y);
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);
	UNUSED_PARAMETER(radius);
	UNUSED_PARAMETER(thickness);
	UNUSED_PARAMETER(color);
}

int
kl_icon_button(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	uint32_t index,
	const struct kl_rect *rect,
	enum kl_icon icon,
	int pixels,
	unsigned flags)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(style);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(index);
	UNUSED_PARAMETER(rect);
	UNUSED_PARAMETER(icon);
	UNUSED_PARAMETER(pixels);
	UNUSED_PARAMETER(flags);
	return 0;
}

/*
 * Runs all pane settings persistence tests under the provided temporary HOME.
 */
int
main(
	int argc,
	char **argv)
{
	/* Requires a writable temporary directory for test HOME sandboxes. */
	if (argc != 2 || argv[1][0] != '/') {
		fprintf(stderr, "usage: keiland-panes-keep-host-test HOME_DIR\n");
		return 2;
	}

	/* Runs each persistence test group in isolation. */
	test_settings_table();
	test_roundtrip_and_reset(argv[1]);
	test_corrupt_and_bounds(argv[1]);
	test_unwritable_dir(argv[1]);
	test_missing_home();
	test_delayed_save(argv[1]);

	/* Prints summary and final PASS/FAIL line. */
	printf("keiland-panes-keep-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("keiland-panes-keep-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: all checks passed. */
	printf("keiland-panes-keep-host-test: PASS\n");
	return 0;
}

/* Records one check outcome and prints failures immediately. */
static void
check(
	const char *name,
	int condition)
{
	/* Increments total check counter and prints failure details if false. */
	test_checks++;
	if (condition)
		return;
	test_failures++;
	printf("FAIL: %s\n", name);
}

/* Writes a complete text file (creating parent directories when needed). */
static int
write_text_file(
	const char *path,
	const char *content)
{
	FILE *file;
	size_t length;
	size_t written;

	/* Opens and writes the file atomically for test setup. */
	file = fopen(path, "w");
	if (file == NULL)
		return errno;
	length = strlen(content);
	written = fwrite(content, 1U, length, file);
	if (fclose(file) != 0 || written != length)
		return EIO;

	/* Succeeded: file written. */
	return 0;
}

/* Reads a small text file into buffer with NUL termination; returns 0 or errno. */
static int
read_text_file(
	const char *path,
	char *buffer,
	size_t capacity)
{
	FILE *file;
	size_t count;

	/* Reads up to capacity - 1 bytes. */
	file = fopen(path, "r");
	if (file == NULL)
		return errno;
	count = fread(buffer, 1U, capacity - 1U, file);
	buffer[count] = '\0';
	(void)fclose(file);

	/* Succeeded: file read. */
	return 0;
}

/* Formats ~/.config/keiland/<app>.conf under home. */
static void
make_conf_path(
	const char *home,
	const char *app,
	char *path,
	size_t capacity)
{
	/* Builds the full application configuration file path. */
	(void)snprintf(path, capacity, "%s/.config/keiland/%s.conf", home, app);
}

/* Verifies that all seven pane keys exist with exact metadata and files.pane.places is absent. */
static void
test_settings_table(void)
{
	static const char *const keys[7] = {
		"mailer.pane.folders",
		"mailer.pane.messages",
		"calendar.pane.calendars",
		"calendar.pane.panel",
		"music.pane.albums",
		"photos.pane.lists",
		"phone.pane.contacts"
	};
	const struct kl_settings_key *row;
	unsigned index;

	/* Checks each of the seven pane keys in settings-keys.c. */
	for (index = 0U; index < 7U; index++) {
		row = kl_settings_key_find(keys[index]);
		check("table-key-found", row != NULL);
		if (row == NULL)
			continue;
		check("table-key-resolver", row->resolver == KL_SETTINGS_RESOLVER_APP);
		check("table-key-type", row->type == KL_SETTINGS_TYPE_INT);
		check("table-key-min", row->minimum == 0);
		check("table-key-max", row->maximum == 2000);
		check("table-key-fallback", row->fallback == 0);
		check("table-key-flags", row->flags == 0U);
	}

	/* Confirms files.pane.places is not registered yet in this stage. */
	row = kl_settings_key_find("files.pane.places");
	check("table-no-files-pane-yet", row == NULL);
}

/* Checks saving, loading, resetting removes the key line, and unrelated lines remain intact. */
static void
test_roundtrip_and_reset(
	const char *base_home)
{
	static const struct pn_spec mail_specs[2] = {
		{ "mailer.pane.folders", PN_LEFT, 180, 360 },
		{ "mailer.pane.messages", PN_LEFT, 260, 600 }
	};
	static const struct pn_spec cal_specs[2] = {
		{ "calendar.pane.panel", PN_RIGHT, 280, 460 },
		{ "calendar.pane.calendars", PN_LEFT, 180, 320 }
	};
	static const struct pn_spec music_specs[1] = {
		{ "music.pane.albums", PN_LEFT, 180, 420 }
	};
	static const struct pn_spec photos_specs[1] = {
		{ "photos.pane.lists", PN_LEFT, 180, 400 }
	};
	static const struct pn_spec phone_specs[1] = {
		{ "phone.pane.contacts", PN_LEFT, 220, 420 }
	};
	struct pn_panes panes;
	struct pn_panes reloaded;
	char home[512];
	char dir[560];
	char conf[600];
	char text[4096];
	int normal[2];
	int error;

	/* Creates an isolated HOME with a pre-existing unrelated line and comment. */
	(void)snprintf(home, sizeof(home), "%s/roundtrip", base_home);
	(void)mkdir(home, 0700);
	(void)snprintf(dir, sizeof(dir), "%s/.config", home);
	(void)mkdir(dir, 0700);
	(void)snprintf(dir, sizeof(dir), "%s/.config/keiland", home);
	(void)mkdir(dir, 0700);
	(void)setenv("HOME", home, 1);

	make_conf_path(home, "mailer", conf, sizeof(conf));
	error = write_text_file(conf, "# user comment\nother.setting=keep-me\n");
	check("roundtrip-seed-conf", error == 0);

	/* Saves both Mail pane widths and verifies both reload and preserve unrelated lines. */
	error = pn_init(&panes, mail_specs, 2U, 440, 0xfd00U);
	check("roundtrip-init", error == 0);
	panes.panes[0].chosen = 290;
	panes.panes[0].save_pending = 1;
	panes.panes[0].save_ready = 1;
	panes.panes[1].chosen = 410;
	panes.panes[1].save_pending = 1;
	panes.panes[1].save_ready = 1;
	error = pn_keep_save(&panes, "mailer", 0ULL, 0);
	check("roundtrip-save-mail", error == 0);
	check("roundtrip-pending-cleared", !panes.panes[0].save_pending && !panes.panes[1].save_pending);

	error = read_text_file(conf, text, sizeof(text));
	check("roundtrip-read-conf", error == 0);
	check("roundtrip-has-comment", strstr(text, "# user comment\n") != NULL);
	check("roundtrip-has-other", strstr(text, "other.setting=keep-me\n") != NULL);
	check("roundtrip-has-folders", strstr(text, "pane.folders=290\n") != NULL);
	check("roundtrip-has-messages", strstr(text, "pane.messages=410\n") != NULL);

	error = pn_init(&reloaded, mail_specs, 2U, 440, 0xfd00U);
	check("roundtrip-reinit", error == 0);
	pn_keep_load(&reloaded, "mailer");
	check("roundtrip-load-folders", reloaded.panes[0].chosen == 290);
	check("roundtrip-load-messages", reloaded.panes[1].chosen == 410);
	normal[0] = 220;
	normal[1] = 340;
	pn_layout(&reloaded, 1400, 10, normal, 3U);
	check("roundtrip-layout-folders", pn_width(&reloaded, 0U) == 290);
	check("roundtrip-layout-messages", pn_width(&reloaded, 1U) == 410);

	/* Resets folders to default (chosen = 0) and checks its line disappears while others stay. */
	reloaded.panes[0].chosen = 0;
	reloaded.panes[0].save_pending = 1;
	reloaded.panes[0].save_ready = 1;
	error = pn_keep_save(&reloaded, "mailer", 0ULL, 0);
	check("roundtrip-reset-save", error == 0);

	error = read_text_file(conf, text, sizeof(text));
	check("roundtrip-read-after-reset", error == 0);
	check("roundtrip-folders-removed", strstr(text, "pane.folders=") == NULL);
	check("roundtrip-messages-kept", strstr(text, "pane.messages=410\n") != NULL);
	check("roundtrip-other-kept", strstr(text, "other.setting=keep-me\n") != NULL);

	/* Verifies saving clamps chosen values outside [minimum, maximum] before writing. */
	reloaded.panes[0].chosen = 999;
	reloaded.panes[0].save_pending = 1;
	reloaded.panes[0].save_ready = 1;
	error = pn_keep_save(&reloaded, "mailer", 0ULL, 0);
	check("roundtrip-clamped-save", error == 0);
	error = read_text_file(conf, text, sizeof(text));
	check("roundtrip-clamped-value", error == 0 && strstr(text, "pane.folders=360\n") != NULL);

	/* Verifies roundtrip across Calendar, Music, Photos, and Phone keys. */
	(void)pn_init(&panes, cal_specs, 2U, 544, 0xfd00U);
	panes.panes[0].chosen = 370;
	panes.panes[0].save_pending = 1;
	panes.panes[0].save_ready = 1;
	panes.panes[1].chosen = 240;
	panes.panes[1].save_pending = 1;
	panes.panes[1].save_ready = 1;
	check("roundtrip-cal-save", pn_keep_save(&panes, "calendar", 0ULL, 0) == 0);
	(void)pn_init(&reloaded, cal_specs, 2U, 544, 0xfd00U);
	pn_keep_load(&reloaded, "calendar");
	check("roundtrip-cal-load", reloaded.panes[0].chosen == 370 && reloaded.panes[1].chosen == 240);

	(void)pn_init(&panes, music_specs, 1U, 420, 0xfd00U);
	panes.panes[0].chosen = 310;
	panes.panes[0].save_pending = 1;
	panes.panes[0].save_ready = 1;
	check("roundtrip-music-save", pn_keep_save(&panes, "music", 0ULL, 0) == 0);
	(void)pn_init(&reloaded, music_specs, 1U, 420, 0xfd00U);
	pn_keep_load(&reloaded, "music");
	check("roundtrip-music-load", reloaded.panes[0].chosen == 310);

	(void)pn_init(&panes, photos_specs, 1U, 360, 0xfd00U);
	panes.panes[0].chosen = 280;
	panes.panes[0].save_pending = 1;
	panes.panes[0].save_ready = 1;
	check("roundtrip-photos-save", pn_keep_save(&panes, "photos", 0ULL, 0) == 0);
	(void)pn_init(&reloaded, photos_specs, 1U, 360, 0xfd00U);
	pn_keep_load(&reloaded, "photos");
	check("roundtrip-photos-load", reloaded.panes[0].chosen == 280);

	(void)pn_init(&panes, phone_specs, 1U, 400, 0xfd00U);
	panes.panes[0].chosen = 350;
	panes.panes[0].save_pending = 1;
	panes.panes[0].save_ready = 1;
	check("roundtrip-phone-save", pn_keep_save(&panes, "phone", 0ULL, 0) == 0);
	(void)pn_init(&reloaded, phone_specs, 1U, 400, 0xfd00U);
	pn_keep_load(&reloaded, "phone");
	check("roundtrip-phone-load", reloaded.panes[0].chosen == 350);
}

/* Checks malformed lines, 99999, -5, abc, and pn_keep_load's own 0..2000 bounds guard. */
static void
test_corrupt_and_bounds(
	const char *base_home)
{
	static const struct pn_spec mail_specs[2] = {
		{ "mailer.pane.folders", PN_LEFT, 180, 360 },
		{ "mailer.pane.messages", PN_LEFT, 260, 600 }
	};
	struct pn_panes panes;
	char home[512];
	char dir[560];
	char conf[600];
	int normal[2];
	int error;

	/* Sets up an isolated HOME for malformed config tests. */
	(void)snprintf(home, sizeof(home), "%s/corrupt", base_home);
	(void)mkdir(home, 0700);
	(void)snprintf(dir, sizeof(dir), "%s/.config", home);
	(void)mkdir(dir, 0700);
	(void)snprintf(dir, sizeof(dir), "%s/.config/keiland", home);
	(void)mkdir(dir, 0700);
	(void)setenv("HOME", home, 1);

	normal[0] = 220;
	normal[1] = 340;
	make_conf_path(home, "mailer", conf, sizeof(conf));

	/* Malformed lines, non-numeric abc, and negative -5 fall back safely to default 0. */
	error = write_text_file(conf,
				"broken line without equals\n"
				"=missing-key\n"
				"pane.folders=abc\n"
				"pane.messages=-5\n");
	check("corrupt-write-abc-neg", error == 0);
	(void)pn_init(&panes, mail_specs, 2U, 440, 0xfd00U);
	pn_keep_load(&panes, "mailer");
	check("corrupt-abc-zero", panes.panes[0].chosen == 0);
	check("corrupt-neg5-zero", panes.panes[1].chosen == 0);
	pn_layout(&panes, 1400, 10, normal, 3U);
	check("corrupt-abc-default-width", pn_width(&panes, 0U) == 220);
	check("corrupt-neg5-default-width", pn_width(&panes, 1U) == 340);

	/* Huge value 99999 in file is clamped by settings-app to 2000, and pn_layout clamps to maximum. */
	error = write_text_file(conf,
				"garbage\n"
				"pane.folders=99999\n"
				"pane.messages=\n");
	check("corrupt-write-99999", error == 0);
	(void)pn_init(&panes, mail_specs, 2U, 440, 0xfd00U);
	pn_keep_load(&panes, "mailer");
	check("corrupt-99999-in-range", panes.panes[0].chosen >= 0 && panes.panes[0].chosen <= 2000);
	check("corrupt-empty-zero", panes.panes[1].chosen == 0);
	pn_layout(&panes, 1400, 10, normal, 3U);
	check("corrupt-99999-layout-bounded", pn_width(&panes, 0U) >= 180 && pn_width(&panes, 0U) <= 360);
	check("corrupt-empty-default-width", pn_width(&panes, 1U) == 340);

	/* Directly verifies pn_keep_load rejects raw kl_settings_get_int values outside 0..2000. */
	test_override_active = 1;
	test_override_value = 99999;
	(void)pn_init(&panes, mail_specs, 2U, 440, 0xfd00U);
	pn_keep_load(&panes, "mailer");
	check("corrupt-direct-99999-zero", panes.panes[0].chosen == 0 && panes.panes[1].chosen == 0);

	test_override_value = -5;
	(void)pn_init(&panes, mail_specs, 2U, 440, 0xfd00U);
	pn_keep_load(&panes, "mailer");
	check("corrupt-direct-neg5-zero", panes.panes[0].chosen == 0 && panes.panes[1].chosen == 0);
	test_override_active = 0;
}

/* Checks unwritable ~/.config/keiland returns errno and clears pending flags so retries stop. */
static void
test_unwritable_dir(
	const char *base_home)
{
	static const struct pn_spec music_specs[1] = {
		{ "music.pane.albums", PN_LEFT, 180, 420 }
	};
	struct pn_panes panes;
	char home[512];
	char cfg[560];
	char dir[600];
	int error;

	/* Creates an unwritable keiland config directory. */
	(void)snprintf(home, sizeof(home), "%s/readonly", base_home);
	(void)mkdir(home, 0700);
	(void)snprintf(cfg, sizeof(cfg), "%s/.config", home);
	(void)mkdir(cfg, 0700);
	(void)snprintf(dir, sizeof(dir), "%s/.config/keiland", home);
	(void)mkdir(dir, 0700);
	(void)chmod(dir, 0500);
	(void)setenv("HOME", home, 1);

	/* First save reports errno and clears pending; second save returns 0 without retrying. */
	(void)pn_init(&panes, music_specs, 1U, 420, 0xfd00U);
	panes.panes[0].chosen = 300;
	panes.panes[0].save_pending = 1;
	panes.panes[0].save_ready = 1;
	error = pn_keep_save(&panes, "music", 0ULL, 0);
	check("unwritable-save-error", error != 0);
	check("unwritable-pending-cleared", !panes.panes[0].save_pending);
	check("unwritable-width-kept-in-mem", panes.panes[0].chosen == 300);
	error = pn_keep_save(&panes, "music", 0ULL, 0);
	check("unwritable-no-retry", error == 0);

	/* Restores permissions so the build directory stays accessible. */
	(void)chmod(dir, 0700);
}

/* Checks missing HOME: load stays default, save returns errno and clears pending flags. */
static void
test_missing_home(void)
{
	static const struct pn_spec music_specs[1] = {
		{ "music.pane.albums", PN_LEFT, 180, 420 }
	};
	struct pn_panes panes;
	int error;

	/* Removes HOME from the environment. */
	(void)unsetenv("HOME");

	/* Load leaves chosen at 0 without failing. */
	(void)pn_init(&panes, music_specs, 1U, 420, 0xfd00U);
	pn_keep_load(&panes, "music");
	check("no-home-load-zero", panes.panes[0].chosen == 0);

	/* Save returns an error and clears pending flags so it does not repeat. */
	panes.panes[0].chosen = 260;
	panes.panes[0].save_pending = 1;
	panes.panes[0].save_ready = 1;
	error = pn_keep_save(&panes, "music", 0ULL, 0);
	check("no-home-save-error", error != 0);
	check("no-home-pending-cleared", !panes.panes[0].save_pending);
	error = pn_keep_save(&panes, "music", 0ULL, 0);
	check("no-home-no-retry", error == 0);
}

/* Checks delayed keyboard saves: skipped before deadline unless all != 0, written at deadline. */
static void
test_delayed_save(
	const char *base_home)
{
	static const struct pn_spec photos_specs[1] = {
		{ "photos.pane.lists", PN_LEFT, 180, 400 }
	};
	struct pn_panes panes;
	struct pn_panes reloaded;
	char home[512];
	char conf[600];
	char text[1024];
	int error;

	/* Sets up an isolated HOME. */
	(void)snprintf(home, sizeof(home), "%s/delayed", base_home);
	(void)mkdir(home, 0700);
	(void)setenv("HOME", home, 1);

	/* Simulates a keyboard change scheduled to save at t = 1500000 us. */
	(void)pn_init(&panes, photos_specs, 1U, 360, 0xfd00U);
	panes.panes[0].chosen = 275;
	panes.panes[0].save_pending = 1;
	panes.panes[0].save_ready = 0;
	panes.panes[0].save_at_us = 1500000ULL;

	/* Before deadline with all=0: does not write or clear pending. */
	error = pn_keep_save(&panes, "photos", 1200000ULL, 0);
	check("delayed-before-ok", error == 0);
	check("delayed-still-pending", panes.panes[0].save_pending == 1);
	make_conf_path(home, "photos", conf, sizeof(conf));
	check("delayed-file-not-yet", read_text_file(conf, text, sizeof(text)) != 0);

	/* With all=1 (shutdown flush): writes immediately even before deadline. */
	error = pn_keep_save(&panes, "photos", 1200000ULL, 1);
	check("delayed-flush-all-ok", error == 0);
	check("delayed-flush-cleared", panes.panes[0].save_pending == 0);
	(void)pn_init(&reloaded, photos_specs, 1U, 360, 0xfd00U);
	pn_keep_load(&reloaded, "photos");
	check("delayed-flush-reloaded", reloaded.panes[0].chosen == 275);

	/* At deadline via pn_tick: promotes to ready and saves with all=0. */
	panes.panes[0].chosen = 315;
	panes.panes[0].save_pending = 1;
	panes.panes[0].save_ready = 0;
	panes.panes[0].save_at_us = 2500000ULL;
	(void)pn_tick(&panes, NULL, 2500000ULL);
	error = pn_keep_save(&panes, "photos", 2500000ULL, 0);
	check("delayed-at-deadline-ok", error == 0);
	(void)pn_init(&reloaded, photos_specs, 1U, 360, 0xfd00U);
	pn_keep_load(&reloaded, "photos");
	check("delayed-at-deadline-reloaded", reloaded.panes[0].chosen == 315);
}
