/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Files' resizable sidebar pane integration (ui.c, ui-panes.c,
 * panes.c, panes-keep.c, touch.c, and libkeiland's drawing, widget, and
 * settings code).
 *
 * Covers untouched pixel identity against pre-change SHA-256 digests, mouse
 * resizing and double-click reset, layout and glass-panel consistency, window
 * shrink/restore and preview toggling, non-interference with list column drags,
 * item drags, rubber bands, incoming drops, and scrollbars, touch scrolling
 * and gesture handoff, inline rename and modal overlays, guide-mode slow-frame
 * dragging, and settings persistence alongside files.column-width.*.
 */

#include "files.h"
#include "mounts.h"
#include "touch.h"
#include "userland/desktop/libkeiland/settings-private.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Marks parameters intentionally unused in host test stubs. */
#define UNUSED_PARAMETER(name) ((void)(name))

/* Deterministic timestamps and standard window dimensions for pixel checks. */
#define TEST_WALL_TIME		1767003600L
#define TEST_FILE_TIME		1767000000L
#define TEST_WIDTH		1120
#define TEST_HEIGHT		720
#define TEST_FILE_COUNT		60

/*
 * Wayland-free host kl_settings instance backed by libkeiland's real
 * settings-cache.c and settings-app.c.
 */
struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
	uint32_t next_request;
};

/*
 * Incremental SHA-256 state for hashing rendered canvas pixel buffers.
 */
struct sha256_ctx {
	uint32_t state[8];
	uint64_t bits;
	uint8_t buf[64];
	size_t used;
};

/*
 * Expected pre-change pixel SHA-256 for one untouched window configuration.
 */
struct pixel_expect {
	int width;
	int glass;
	int mode;
	const char *mode_name;
	int expected_sidebar;
	int match_before;
	const char *sha256;
};

/*
 * Host test fixture: one Files application, canvas, pixel buffer, and touch
 * recognizer wired in the same order as main.c.
 */
struct test_env {
	struct fm_app app;
	struct fm_touch touch;
	struct kl_canvas canvas;
	uint32_t *pixels;
	int width;
	int height;
	int pointer_x;
	int pointer_y;
};

/* SHA-256 round constants (FIPS 180-4). */
static const uint32_t sha256_k[64] = {
	0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
	0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
	0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
	0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
	0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
	0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
	0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
	0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
	0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
	0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
	0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
	0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
	0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
	0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
	0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
	0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

/* Pre-change pixel digests captured on the unmodified tree with the same fixture. */
static const struct pixel_expect pixel_baselines[] = {
	{ 1120, 0, 0, "icons",      212, 1, "21f96043cd5938d90d9cb1651542fe35a76f9efdf655dd7d73d4cb5dfcdf4b89" },
	{ 1120, 0, 1, "list",       212, 1, "7a551f0765893f63319303f207dd728d03c1e27e303de414dedc8521c9c53187" },
	{ 1120, 0, 2, "preview",    212, 1, "acdceb7710389f63f2af1c84aca30d29508c51bdc69d34c9d30548be0c5a3b2a" },
	{ 1120, 0, 3, "no-sidebar",   0, 1, "c66036220079036ea7c302dfc1a691bbcc9288bcb82fb9ce6942ab4fcc2e2fdc" },
	{ 1120, 1, 0, "icons",      212, 1, "46966d81779151dcb4258273bea1429ca8b4121f3bac079a0a843a37beb1358b" },
	{ 1120, 1, 1, "list",       212, 1, "5f6888ba8a1c87eed40c34fc3195310fbd66158896be77ceab08e5b8f868f2ea" },
	{ 1120, 1, 2, "preview",    212, 1, "be336619bfa413fa5747dc9456ac1f04bdb8fca3eda7036526bedf743fb0b057" },
	{ 1120, 1, 3, "no-sidebar",   0, 1, "835275774f340ed9da1d3992abebcc4bb4de99bd539d0e27d3b8859dd5927e0f" },
	{  800, 0, 0, "icons",      212, 1, "bb1cd602102d4b412e3648586233c5e71b07d83e38e240bfb9dc34ae19abb31f" },
	{  800, 0, 1, "list",       212, 1, "8034b455388654bd9cb0fdd5963596c2f819b854329ff495c0c068ca5069235f" },
	{  800, 0, 2, "preview",    180, 0, "da1b53f800ebc1cbec39e6f84bbcf45dc439daae1c3a82f82886855719e98598" },
	{  800, 0, 3, "no-sidebar",   0, 1, "01e1db19fb185c394d4727afc2e508c0d064dfd1c8d7dc401a11210bb8dc34d6" },
	{  800, 1, 0, "icons",      212, 1, "2090f3a154de686a9d57b97da6de49b97ae6b981a347d64dc9e69b4ce6a384b4" },
	{  800, 1, 1, "list",       212, 1, "6df9dc71c0f0d77d59c0ca0a823c8d507b120fed272f182ba57efea09ad3d0fa" },
	{  800, 1, 2, "preview",    180, 0, "7cb62bad26fb3833210468461d0f0959c9be24edc58f83497f4df1f334bfb282" },
	{  800, 1, 3, "no-sidebar",   0, 1, "f20bb771515079811c39e1c2e7d059b26c948ff13a13ce1bd3280500e89b9bb9" },
	{  856, 0, 2, "preview",    212, 1, "adffbbf7564dc6ff3eae16c0e6a738d3d05f8c53c95f8e71de444819efebaba3" },
	{  856, 1, 2, "preview",    212, 1, "7ef4b01d9ddaf76ea5a168619ba8cdabf2374df7da4bb10085a2e2120ac6dcda" }
};

/* Cumulative check and failure counters across all test groups. */
static unsigned test_checks;
static unsigned test_failures;

/* Shared test environment kept at file scope because struct fm_app is large. */
static struct test_env test_main_env;
static struct test_env test_ref_env;

/* Static helper declarations. */
static void check(const char *name, int condition);
static uint32_t sha256_rotr(uint32_t value, unsigned shift);
static void sha256_block(struct sha256_ctx *ctx, const uint8_t block[64]);
static void sha256_init(struct sha256_ctx *ctx);
static void sha256_update(struct sha256_ctx *ctx, const uint8_t *data, size_t len);
static void sha256_final(struct sha256_ctx *ctx, uint8_t digest[32]);
static void hash_pixels(const uint32_t *pixels, size_t count, char hex[65]);
static int setup_home(const char *home);
static int setup_folder(const char *folder);
static int env_init(struct test_env *env, struct kl_text *text, const char *folder, int width, int height);
static void env_release(struct test_env *env);
static int env_resize(struct test_env *env, int width, int height);
static int env_draw(struct test_env *env, uint64_t started_us, uint64_t ended_us);
static void env_window_event(struct test_env *env, const struct fm_event *event, int use_panes);
static unsigned env_touch_area(struct test_env *env, int x, int y);
static void env_touch_pointer(struct test_env *env, const struct fm_touch_pointer *made);
static void env_touch_round(struct test_env *env, struct fm_touch_event *events, unsigned count, uint64_t now_us, int use_panes);
static struct fm_event make_motion(int x, int y, uint64_t time_ms);
static struct fm_event make_button(uint32_t button, int pressed, int x, int y, uint64_t time_ms);
static struct fm_event make_leave(uint64_t time_ms);
static struct fm_event make_key(uint32_t key, int pressed, uint64_t time_ms);
static struct fm_event make_text(const char *text, uint64_t time_ms);
static struct fm_event make_drop_enter(int x, int y, uint64_t time_ms);
static struct fm_event make_drop_leave(uint64_t time_ms);
static struct fm_touch_event make_touch_down(int32_t id, float x, float y, uint64_t arrival_us);
static struct fm_touch_event make_touch_motion(int32_t id, float x, float y, uint64_t arrival_us);
static struct fm_touch_event make_touch_up(int32_t id, uint64_t arrival_us);
static struct fm_touch_event make_touch_cancel(uint64_t arrival_us);
static struct fm_touch_event make_touch_pad(float dy, uint64_t arrival_us);
static struct fm_touch_event make_touch_pad_stop(uint64_t arrival_us);
static int rect_equal(const struct kl_rect *a, const struct kl_rect *b);
static int find_hit(const struct fm_app *app, unsigned kind, int index, struct kl_rect *rect);
static int write_text_file(const char *path, const char *content);
static int read_text_file(const char *path, char *buffer, size_t capacity);
static void test_group1_pixels(struct kl_text *text, const char *root, const char *folder);
static void test_group2_resize(struct kl_text *text, const char *root, const char *folder);
static void test_group3_no_conflict(struct kl_text *text, const char *root, const char *folder);
static void test_group4_touch(struct kl_text *text, const char *root, const char *folder);
static void test_group5_rename_and_overlays(struct kl_text *text, const char *root, const char *folder);
static void test_group6_guide_mode(struct kl_text *text, const char *root, const char *folder);
static void test_group7_settings(struct kl_text *text, const char *root, const char *folder);
static void test_group8_drop(struct kl_text *text, const char *root, const char *folder);
static void test_desktop_place(const char *home);
static void write_text(const char *path, const char *text);
static int sidebar_line(const char *home, const char *folder);

/*
 * Host appearance stub returning the light appearance for deterministic rendering.
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	UNUSED_PARAMETER(appearance);

	/* Reports the light appearance. */
	return KL_APPEARANCE_LIGHT;
}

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

	/* Initializes the cache and loads the app file when HOME is an absolute path. */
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
	/* Frees the settings record. */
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

	/* Reads the cached value. */
	error = settings_cache_get(&settings->cache, key, value, size, flags);
	if (error != 0)
		return error;

	/* Succeeded: key value copied. */
	return 0;
}

/*
 * Parses a key's integer value from the host settings store or returns fallback.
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

	/* Reads the raw text and validates it against the key table. */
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
 * Validates and persists one setting to the application's file under HOME.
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

	/* Updates the in-memory cache. */
	settings_cache_set(&settings->cache, key, value, 0U, 1U);
	if (request != NULL)
		*request = settings->next_request;
	settings->next_request++;

	/* Succeeded: setting saved. */
	return 0;
}

/*
 * Formats an integer setting and stores it via kl_settings_set.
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

	/* Updates the in-memory cache back to the default value. */
	(void)snprintf(fallback, sizeof(fallback), "%d", found->fallback);
	settings_cache_set(&settings->cache, key, fallback, KL_SETTINGS_DEFAULT, 1U);
	if (request != NULL)
		*request = settings->next_request;
	settings->next_request++;

	/* Succeeded: setting reset. */
	return 0;
}

/*
 * Starts inline renaming of the selected item in host tests without touching disk.
 */
void
fm_action_rename_begin(
	struct fm_app *app)
{
	struct fm_tab *tab;
	struct fm_entry *entry;
	const char *dot;
	size_t stem;
	int index;
	int error;

	/* Picks the cursor item or first selected item. */
	tab = fm_ui_tab(app);
	index = tab->cursor;
	if (index < 0 || (size_t)index >= tab->listing.count || tab->listing.entries[index].selected == 0)
		index = fm_select_first(tab);
	if (index < 0)
		return;
	entry = &tab->listing.entries[index];

	/* Selects the stem and opens Files' real kl_field rename state. */
	stem = strlen(entry->name);
	dot = strrchr(entry->name, '.');
	if (dot != NULL && dot != entry->name && entry->folder == 0)
		stem = (size_t)(dot - entry->name);
	error = fm_path_copy(app->rename_path, sizeof(app->rename_path), entry->path);
	if (error != 0)
		return;
	error = fm_rename_start(app, entry->name, stem);
	if (error != 0)
		return;
	fm_select_only(tab, index);
	app->focus = FM_FOCUS_RENAME;
	app->dirty = 1;
}

/*
 * Ends inline renaming in host tests without modifying files on disk.
 */
void
fm_action_rename_end(
	struct fm_app *app,
	int commit)
{
	UNUSED_PARAMETER(commit);

	/* Returns focus to content. */
	app->focus = FM_FOCUS_CONTENT;
	app->dirty = 1;
}

/*
 * Reports the current tab's folder path when showing a folder.
 */
const char *
fm_current_folder(
	struct fm_app *app)
{
	struct fm_tab *tab;
	const struct fm_location *location;

	/* Returns the folder path when the current location is a folder. */
	tab = fm_ui_tab(app);
	location = &tab->history[tab->history_index].location;
	if (location->kind != FM_LOCATION_FOLDER)
		return NULL;
	return location->path;
}

/*
 * Collects newly allocated copies of the selected items' paths for ui-drag.c.
 */
int
fm_selected_paths(
	struct fm_app *app,
	char ***paths,
	size_t *count)
{
	struct fm_tab *tab;
	char **list;
	size_t index;
	size_t used;
	size_t len;

	/* Allocates a pointer array sized for the current listing. */
	*paths = NULL;
	*count = 0U;
	tab = fm_ui_tab(app);
	if (tab->listing.count == 0U)
		return 0;
	list = calloc(tab->listing.count, sizeof(list[0]));
	if (list == NULL)
		return ENOMEM;

	/* Copies each selected entry's path. */
	used = 0U;
	for (index = 0U; index < tab->listing.count; index++) {
		if (tab->listing.entries[index].selected == 0)
			continue;
		len = strlen(tab->listing.entries[index].path);
		list[used] = malloc(len + 1U);
		if (list[used] == NULL) {
			fm_paths_free(list, used);
			return ENOMEM;
		}
		memcpy(list[used], tab->listing.entries[index].path, len + 1U);
		used++;
	}

	/* Returns the selected path list. */
	if (used == 0U) {
		free(list);
		return 0;
	}
	*paths = list;
	*count = used;
	return 0;
}

/*
 * Copies a bounded path string into dst; returns 0 or ENAMETOOLONG.
 */
int
fm_path_copy(
	char *dst,
	size_t sz,
	const char *src)
{
	int written;

	/* Formats and checks truncation. */
	written = snprintf(dst, sz, "%s", src);
	if (written < 0 || (size_t)written >= sz)
		return ENAMETOOLONG;

	/* Succeeded: path copied. */
	return 0;
}

/*
 * Joins two path components with a slash; returns 0 or ENAMETOOLONG.
 */
int
fm_path_join(
	char *dst,
	size_t sz,
	const char *a,
	const char *b)
{
	int written;

	/* Formats and checks truncation. */
	written = snprintf(dst, sz, "%s/%s", a, b);
	if (written < 0 || (size_t)written >= sz)
		return ENAMETOOLONG;

	/* Succeeded: path joined. */
	return 0;
}

/*
 * Frees an array of allocated path strings.
 */
void
fm_paths_free(
	char **paths,
	size_t count)
{
	size_t index;

	/* Frees each string and the pointer table. */
	for (index = 0U; index < count; index++)
		free(paths[index]);
	free(paths);
}

/* Minimal host stubs for file operations, preview processes, and compositor bridges not exercised here. */
void fm_action_copy(struct fm_app *a, int c) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(c); }
void fm_action_paste(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_duplicate(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_trash(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_delete(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_trash_paths(struct fm_app *a, char *const *p, size_t c) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(p); UNUSED_PARAMETER(c); }
void fm_action_empty_trash(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_clear_recents(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_confirm(struct fm_app *a, int c) { UNUSED_PARAMETER(c); a->dialog = FM_DIALOG_NONE; a->dirty = 1; }
void fm_action_put_back(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_new_folder(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_undo(struct fm_app *a, int r) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(r); }
void fm_action_cancel_task(struct fm_app *a, int i) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(i); }
void fm_action_add_favorite(struct fm_app *a) { UNUSED_PARAMETER(a); }
int fm_action_transfer(struct fm_app *a, unsigned k, char *const *p, size_t c, const char *d) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(k); UNUSED_PARAMETER(p); UNUSED_PARAMETER(c); UNUSED_PARAMETER(d); return 0; }
int fm_action_trash_fallback(struct fm_app *a, char *const *p, size_t c) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(p); UNUSED_PARAMETER(c); return 0; }
void fm_action_collision(struct fm_app *a, unsigned ans) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(ans); }
void fm_action_collision_cancel(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_collision_all(struct fm_app *a) { UNUSED_PARAMETER(a); }
size_t fm_action_collision_left(const struct fm_app *a) { UNUSED_PARAMETER(a); return 0U; }
void fm_action_remove_favorite(struct fm_app *a, int p) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(p); }
int fm_actions_tick(struct fm_app *a) { UNUSED_PARAMETER(a); return 0; }
void fm_task_told(const struct fm_task *t, struct fm_task_progress *p) { UNUSED_PARAMETER(t); memset(p, 0, sizeof(*p)); }
void fm_actions_release(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_extract_add(struct fm_app *a, const char *p) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(p); }
int fm_extract_tick(struct fm_app *a) { UNUSED_PARAMETER(a); return 0; }
void fm_extract_cancel(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_extract_close(struct fm_app *a) { UNUSED_PARAMETER(a); }
int fm_extract_text(const struct fm_app *a, char *t, size_t s) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(t); UNUSED_PARAMETER(s); return 0; }
int fm_apps_is_extract(const struct ow_way *o) { UNUSED_PARAMETER(o); return 0; }
void fm_ui_action(struct fm_app *a, unsigned act) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(act); }
void fm_desktop_rename_end(struct fm_app *a, int c) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(c); }
int fm_clip_get(unsigned *m, char ***p, size_t *c) { *m = 0U; *p = NULL; *c = 0U; return ENOENT; }
int fm_path_parent(const char *p, char *dst, size_t sz) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(dst); UNUSED_PARAMETER(sz); return ENOENT; }
int fm_trash_path(char *p, size_t s) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(s); return ENOENT; }
int fm_trash_info_read(const char *t, const char *n, char *o, size_t s, time_t *d) { UNUSED_PARAMETER(t); UNUSED_PARAMETER(n); UNUSED_PARAMETER(o); UNUSED_PARAMETER(s); UNUSED_PARAMETER(d); return ENOENT; }
int fm_trash_list(char ***trashes, size_t *count) { *trashes = NULL; *count = 0U; return 0; }
void fm_search_start(struct fm_search *s, const char *q, const char *b, int h) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(q); UNUSED_PARAMETER(b); UNUSED_PARAMETER(h); }
int fm_search_step(struct fm_search *s, struct fm_listing *l, uint64_t m) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(l); UNUSED_PARAMETER(m); return 0; }
void fm_search_stop(struct fm_search *s) { s->active = 0; }
const struct kl_image *fm_thumb_get(struct fm_app *a, const char *p, time_t m) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(p); UNUSED_PARAMETER(m); return NULL; }
int fm_thumb_tick(struct fm_app *a) { UNUSED_PARAMETER(a); return 0; }
int fm_thumb_busy(void) { return 0; }
int fm_thumb_maker_free(void) { return 0; }
void fm_thumb_release(struct fm_app *a) { UNUSED_PARAMETER(a); }
int fm_thumb_kind(const struct fm_entry *e) { UNUSED_PARAMETER(e); return 0; }
int fm_picture_begin(unsigned w, const char *p, int wi, int h) { UNUSED_PARAMETER(w); UNUSED_PARAMETER(p); UNUSED_PARAMETER(wi); UNUSED_PARAMETER(h); return ENOENT; }
int fm_picture_follow(unsigned w, struct kl_image *im, int *e) { UNUSED_PARAMETER(w); UNUSED_PARAMETER(im); if (e != NULL) *e = 0; return 0; }
void fm_picture_cancel(unsigned w) { UNUSED_PARAMETER(w); }
int fm_picture_busy(void) { return 0; }
void fm_image_fit(int w, int h, int bw, int bh, int *fw, int *fh) { UNUSED_PARAMETER(w); UNUSED_PARAMETER(h); *fw = bw; *fh = bh; }
void fm_peek_read(struct fm_peek *pk, const struct fm_entry *e) { memset(pk, 0, sizeof(*pk)); pk->mime = e->mime; }
void fm_peek_read_entry(struct fm_peek *pk, const struct fm_entry *e, int sniff) { UNUSED_PARAMETER(sniff); memset(pk, 0, sizeof(*pk)); pk->mime = e->mime; }
void fm_peek_picture(struct fm_peek *pk, int s) { UNUSED_PARAMETER(pk); UNUSED_PARAMETER(s); }
int fm_peek_tick(struct fm_peek *pk) { UNUSED_PARAMETER(pk); return 0; }
void fm_peek_release(struct fm_peek *pk) { UNUSED_PARAMETER(pk); }
int fm_apps_for(const char *p, const struct fm_mime *m, mode_t md, struct ow_way *o, int c) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(m); UNUSED_PARAMETER(md); UNUSED_PARAMETER(o); UNUSED_PARAMETER(c); return 0; }
int fm_apps_is_quicklook(const struct ow_way *o) { UNUSED_PARAMETER(o); return 0; }
int fm_apps_has_default(const char *t) { UNUSED_PARAMETER(t); return 0; }
int fm_apps_launch(const struct ow_way *o, const char *p) { UNUSED_PARAMETER(o); UNUSED_PARAMETER(p); return 0; }
int fm_info_gather(struct fm_info *in, const char *p) { memset(in, 0, sizeof(*in)); in->checksum_descriptor = -1; in->mime = fm_mime_guess(p, S_IFREG); snprintf(in->path, sizeof(in->path), "%s", p); return 0; }
int fm_info_gather_path(struct fm_info *in, const char *p, int sniff) { UNUSED_PARAMETER(sniff); return fm_info_gather(in, p); }
int fm_info_checksum_start(struct fm_info *in) { UNUSED_PARAMETER(in); return 0; }
int fm_info_checksum_step(struct fm_info *in, uint64_t b) { UNUSED_PARAMETER(in); UNUSED_PARAMETER(b); return 0; }
int fm_info_size_add(struct fm_info *in, const char *p) { UNUSED_PARAMETER(in); UNUSED_PARAMETER(p); return 0; }
int fm_info_size_step(struct fm_info *in, uint64_t b) { UNUSED_PARAMETER(in); UNUSED_PARAMETER(b); return 0; }
uint64_t fm_ops_clock(void) { return 0; }
void fm_info_release(struct fm_info *in) { UNUSED_PARAMETER(in); }
void fm_mode_text(mode_t m, char *t, size_t s) { UNUSED_PARAMETER(m); snprintf(t, s, "-rw-r--r--"); }
const char *fm_task_folder(const struct fm_task *t, size_t i) { UNUSED_PARAMETER(t); UNUSED_PARAMETER(i); return ""; }
int fm_task_can_merge(const struct fm_task *t, size_t i) { UNUSED_PARAMETER(t); UNUSED_PARAMETER(i); return 0; }
int fm_task_doubled(const struct fm_task *t, size_t i) { UNUSED_PARAMETER(t); UNUSED_PARAMETER(i); return 0; }
int kl_recent_list(struct kl_recent_item *it, size_t c, size_t *n) { UNUSED_PARAMETER(it); UNUSED_PARAMETER(c); *n = 0U; return 0; }
int kl_recent_add(const char *p, const char *a) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(a); return 0; }
int kl_recent_keep(int *k) { if (k != NULL) *k = 1; return 0; }

/*
 * Runs all seven host test groups for Files' resizable sidebar pane.
 */
int
main(
	int argc,
	char **argv)
{
	struct kl_text text;
	char folder[FM_PATH_MAX];
	int error;

	/* Requires font paths and a scratch work directory. */
	if (argc < 4) {
		fprintf(stderr, "usage: %s FONT FALLBACK WORKDIR\n", argv[0]);
		return 2;
	}

	/* Fixes timezone to UTC so list view timestamps match across environments. */
	setenv("TZ", "UTC", 1);
	tzset();

	/* The mounts told, none of them a server's: the sidebar's folders are checked. */
	fm_mounts_set(NULL, 0U);

	/* Creates the 60-file test folder once for all groups. */
	snprintf(folder, sizeof(folder), "%s/testdir", argv[3]);
	error = setup_folder(folder);
	if (error != 0) {
		fprintf(stderr, "files-panes-host-test: FAIL (fixture)\n");
		return 2;
	}

	/* Opens the fonts and initializes Files' theme palette. */
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "files-panes-host-test: FAIL (fonts)\n");
		return 2;
	}
	fm_palette_set();

	/* Runs all eight groups in order. */
	test_group1_pixels(&text, argv[3], folder);
	test_group2_resize(&text, argv[3], folder);
	test_group3_no_conflict(&text, argv[3], folder);
	test_group4_touch(&text, argv[3], folder);
	test_group5_rename_and_overlays(&text, argv[3], folder);
	test_group6_guide_mode(&text, argv[3], folder);
	test_group7_settings(&text, argv[3], folder);
	test_group8_drop(&text, argv[3], folder);

	/* Releases the fonts and reports the final summary. */
	kl_text_close(&text);
	printf("files-panes-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("files-panes-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: all checks passed. */
	printf("files-panes-host-test: PASS\n");
	return 0;
}

/* Records one check outcome and logs any failure immediately. */
static void
check(
	const char *name,
	int condition)
{
	/* Counts checks and prints a line for each failure. */
	test_checks++;
	if (condition != 0)
		return;
	test_failures++;
	printf("FAIL: %s\n", name);
}

/* Rotates a 32-bit word right by shift bits. */
static uint32_t
sha256_rotr(
	uint32_t value,
	unsigned shift)
{
	/* Reports the right-rotated word. */
	return (value >> shift) | (value << (32U - shift));
}

/* Compresses one 64-byte SHA-256 message block. */
static void
sha256_block(
	struct sha256_ctx *ctx,
	const uint8_t block[64])
{
	uint32_t w[64];
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t e;
	uint32_t f;
	uint32_t g;
	uint32_t h;
	uint32_t s0;
	uint32_t s1;
	uint32_t ch;
	uint32_t maj;
	uint32_t t1;
	uint32_t t2;
	int i;

	/* Expands the 16 big-endian input words into the 64-word schedule. */
	for (i = 0; i < 16; i++) {
		w[i] = ((uint32_t)block[i * 4] << 24) |
		       ((uint32_t)block[i * 4 + 1] << 16) |
		       ((uint32_t)block[i * 4 + 2] << 8) |
		       (uint32_t)block[i * 4 + 3];
	}

	/* Computes the remaining 48 schedule words. */
	for (i = 16; i < 64; i++) {
		s0 = sha256_rotr(w[i - 15], 7U) ^ sha256_rotr(w[i - 15], 18U) ^ (w[i - 15] >> 3);
		s1 = sha256_rotr(w[i - 2], 17U) ^ sha256_rotr(w[i - 2], 19U) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}

	/* Runs the 64 compression rounds. */
	a = ctx->state[0];
	b = ctx->state[1];
	c = ctx->state[2];
	d = ctx->state[3];
	e = ctx->state[4];
	f = ctx->state[5];
	g = ctx->state[6];
	h = ctx->state[7];
	for (i = 0; i < 64; i++) {
		s1 = sha256_rotr(e, 6U) ^ sha256_rotr(e, 11U) ^ sha256_rotr(e, 25U);
		ch = (e & f) ^ ((~e) & g);
		t1 = h + s1 + ch + sha256_k[i] + w[i];
		s0 = sha256_rotr(a, 2U) ^ sha256_rotr(a, 13U) ^ sha256_rotr(a, 22U);
		maj = (a & b) ^ (a & c) ^ (b & c);
		t2 = s0 + maj;
		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}

	/* Adds the compressed chunk back into the running hash state. */
	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;
	ctx->state[4] += e;
	ctx->state[5] += f;
	ctx->state[6] += g;
	ctx->state[7] += h;
}

/* Initializes a SHA-256 context with FIPS 180-4 initial values. */
static void
sha256_init(
	struct sha256_ctx *ctx)
{
	/* Clears buffered data and loads standard initial hash words. */
	memset(ctx, 0, sizeof(*ctx));
	ctx->state[0] = 0x6a09e667U;
	ctx->state[1] = 0xbb67ae85U;
	ctx->state[2] = 0x3c6ef372U;
	ctx->state[3] = 0xa54ff53aU;
	ctx->state[4] = 0x510e527fU;
	ctx->state[5] = 0x9b05688cU;
	ctx->state[6] = 0x1f83d9abU;
	ctx->state[7] = 0x5be0cd19U;
}

/* Feeds bytes into the SHA-256 context. */
static void
sha256_update(
	struct sha256_ctx *ctx,
	const uint8_t *data,
	size_t len)
{
	size_t i;

	/* Buffers bytes and compresses each full 64-byte block. */
	for (i = 0U; i < len; i++) {
		ctx->buf[ctx->used] = data[i];
		ctx->used++;
		ctx->bits += 8ULL;
		if (ctx->used == 64U) {
			sha256_block(ctx, ctx->buf);
			ctx->used = 0U;
		}
	}
}

/* Pads the message and writes the 32-byte SHA-256 digest. */
static void
sha256_final(
	struct sha256_ctx *ctx,
	uint8_t digest[32])
{
	uint64_t bits;
	uint8_t pad;
	uint8_t len_bytes[8];
	int i;

	/* Appends the 0x80 bit and zero padding up to byte 56. */
	bits = ctx->bits;
	pad = 0x80U;
	sha256_update(ctx, &pad, 1U);
	pad = 0x00U;
	while (ctx->used != 56U)
		sha256_update(ctx, &pad, 1U);

	/* Appends the 64-bit big-endian bit length. */
	for (i = 7; i >= 0; i--)
		len_bytes[7 - i] = (uint8_t)((bits >> (i * 8)) & 0xffU);
	sha256_update(ctx, len_bytes, 8U);

	/* Serializes the final state as big-endian bytes. */
	for (i = 0; i < 8; i++) {
		digest[i * 4] = (uint8_t)((ctx->state[i] >> 24) & 0xffU);
		digest[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xffU);
		digest[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 8) & 0xffU);
		digest[i * 4 + 3] = (uint8_t)(ctx->state[i] & 0xffU);
	}
}

/* Computes the lowercase hex SHA-256 of a little-endian uint32_t pixel buffer. */
static void
hash_pixels(
	const uint32_t *pixels,
	size_t count,
	char hex[65])
{
	struct sha256_ctx ctx;
	uint8_t digest[32];
	uint8_t word[4];
	size_t i;

	/* Hashes every pixel word in little-endian byte order. */
	sha256_init(&ctx);
	for (i = 0U; i < count; i++) {
		word[0] = (uint8_t)(pixels[i] & 0xffU);
		word[1] = (uint8_t)((pixels[i] >> 8) & 0xffU);
		word[2] = (uint8_t)((pixels[i] >> 16) & 0xffU);
		word[3] = (uint8_t)((pixels[i] >> 24) & 0xffU);
		sha256_update(&ctx, word, 4U);
	}
	sha256_final(&ctx, digest);

	/* Formats the 32 digest bytes as hex. */
	for (i = 0U; i < 32U; i++)
		snprintf(hex + i * 2U, 3U, "%02x", digest[i]);
	hex[64] = '\0';
}

/* Prepares an isolated HOME directory and points HOME/XDG variables at it. */
static int
setup_home(
	const char *home)
{
	static const char *const subdirs[] = {
		"Desktop", "Documents", "Downloads", "Pictures", "Music", "Videos",
		".config", ".config/keiland", ".local", ".local/share", ".cache"
	};
	char path[FM_PATH_MAX];
	int i;

	/* Creates standard home folders so sidebar places are deterministic. */
	(void)mkdir(home, 0755);
	for (i = 0; i < 11; i++) {
		snprintf(path, sizeof(path), "%s/%s", home, subdirs[i]);
		(void)mkdir(path, 0755);
	}

	/* Redirects HOME and XDG directories inside the test home. */
	setenv("HOME", home, 1);
	snprintf(path, sizeof(path), "%s/.config", home);
	setenv("XDG_CONFIG_HOME", path, 1);
	snprintf(path, sizeof(path), "%s/.local/share", home);
	setenv("XDG_DATA_HOME", path, 1);
	snprintf(path, sizeof(path), "%s/.cache", home);
	setenv("XDG_CACHE_HOME", path, 1);

	/* Succeeded: isolated home ready. */
	return 0;
}

/* Creates a folder with 60 empty files stamped with a deterministic mtime. */
static int
setup_folder(
	const char *folder)
{
	char path[FM_PATH_MAX];
	struct timespec ts[2];
	int fd;
	int i;

	/* Creates the directory and 60 empty files with identical timestamps. */
	(void)mkdir(folder, 0755);
	ts[0].tv_sec = TEST_FILE_TIME;
	ts[0].tv_nsec = 0;
	ts[1].tv_sec = TEST_FILE_TIME;
	ts[1].tv_nsec = 0;
	for (i = 0; i < TEST_FILE_COUNT; i++) {
		snprintf(path, sizeof(path), "%s/file-%02d.txt", folder, i);
		fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
		if (fd < 0)
			return -1;
		close(fd);
		(void)utimensat(AT_FDCWD, path, ts, 0);
	}

	/* Succeeded: 60 empty files created. */
	return 0;
}

/* Initializes a test_env with Files, a touch controller, and a canvas. */
static int
env_init(
	struct test_env *env,
	struct kl_text *text,
	const char *folder,
	int width,
	int height)
{
	int error;

	/* Clears state and initializes Files on the test folder. */
	memset(env, 0, sizeof(*env));
	error = fm_app_init(&env->app, text, folder);
	if (error != 0)
		return error;
	snprintf(env->app.user, sizeof(env->app.user), "testuser");
	env->app.wall = TEST_WALL_TIME;
	env->app.now = 1000000ULL;

	/* Opens the touch controller. */
	error = fm_touch_open(&env->touch);
	if (error != 0) {
		fm_app_release(&env->app);
		return error;
	}

	/* Allocates the pixel buffer and initializes the canvas. */
	error = env_resize(env, width, height);
	if (error != 0) {
		fm_touch_close(&env->touch);
		fm_app_release(&env->app);
		return error;
	}

	/* Succeeded: test environment ready. */
	return 0;
}

/* Releases a test_env's Files state, touch controller, and canvas. */
static void
env_release(
	struct test_env *env)
{
	/* Tears down every resource in reverse creation order. */
	kl_canvas_release(&env->canvas);
	free(env->pixels);
	env->pixels = NULL;
	fm_touch_close(&env->touch);
	fm_app_release(&env->app);
}

/* Reallocates the test canvas at a new size and cancels any active pane drag. */
static int
env_resize(
	struct test_env *env,
	int width,
	int height)
{
	uint32_t *next;
	int error;

	/* Reallocates the pixel buffer for the new dimensions. */
	next = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
	if (next == NULL)
		return ENOMEM;
	kl_canvas_release(&env->canvas);
	free(env->pixels);
	env->pixels = next;
	env->width = width;
	env->height = height;

	/* Initializes the canvas at 100 percent scale and marks the frame dirty. */
	error = kl_canvas_init(&env->canvas, env->pixels, (size_t)width, width, height);
	if (error != 0)
		return error;
	kl_canvas_set_scale(&env->canvas, KL_SCALE_BASE);
	env->app.scale = KL_SCALE_BASE;
	env->app.dirty = 1;

	/* Succeeded: canvas resized. */
	return 0;
}

/* Runs one frame cycle (settle hover, draw, rename_take, panes_drawn); returns 0 none, 1 partial, 2 whole. */
static int
env_draw(
	struct test_env *env,
	uint64_t started_us,
	uint64_t ended_us)
{
	int whole;

	/* Settles hover changes before deciding whether anything must be drawn. */
	fm_input_hover_settle(&env->app);
	if (env->app.dirty == 0 && env->app.damage_pending == 0)
		return 0;

	/* Draws the frame, checks inline rename completion, and reports frame time. */
	env->app.wall = TEST_WALL_TIME;
	fm_ui_draw(&env->app, &env->canvas);
	fm_rename_take(&env->app);
	whole = 0;
	if (env->app.frame_partial == 0)
		whole = 1;
	fm_panes_drawn(&env->app, started_us, ended_us, whole);

	/* Reports whether the frame drew the whole window or damaged parts. */
	if (whole != 0)
		return 2;
	return 1;
}

/* Dispatches one window event in the same order as main.c's fm_window_take loop. */
static void
env_window_event(
	struct test_env *env,
	const struct fm_event *event,
	int use_panes)
{
	int taken;

	/* Tracks pointer coordinates for touchpad events. */
	if (event->type == FM_EVENT_MOTION || event->type == FM_EVENT_BUTTON) {
		env->pointer_x = event->x;
		env->pointer_y = event->y;
	}

	/* Offers the event to the panes first when enabled. */
	if (use_panes != 0) {
		taken = fm_panes_event(&env->app, event);
		if (taken != 0)
			return;
	}

	/* Delivers unclaimed events to Files' UI dispatcher. */
	fm_ui_event(&env->app, event);
}

/* Classifies the touch area under (x, y) identically to main.c's main_touch_area. */
static unsigned
env_touch_area(
	struct test_env *env,
	int x,
	int y)
{
	unsigned kind;
	int index;

	/* Modal overlays route touches as pointer clicks. */
	if (env->app.dialog != 0U)
		return FM_TOUCH_OTHER;
	if (env->app.desktop != 0)
		return FM_TOUCH_CONTENT;
	if (env->app.quicklook != 0)
		return FM_TOUCH_OTHER;
	if (env->app.info_open != 0)
		return FM_TOUCH_OTHER;

	/* Non-scrolling controls take touches as clicks. */
	(void)fm_input_hit_at(&env->app, x, y, &kind, &index);
	switch (kind) {
	case FM_HIT_OVERLAY:
	case FM_HIT_BUTTON:
	case FM_HIT_TAB:
	case FM_HIT_TAB_CLOSE:
	case FM_HIT_SCOPE:
	case FM_HIT_HEADER:
	case FM_HIT_SECTION:
		return FM_TOUCH_OTHER;
	default:
		break;
	}

	/* Sidebar scrolls. */
	if (x >= env->app.layout.sidebar.x &&
	    x < env->app.layout.sidebar.x + env->app.layout.sidebar.width &&
	    y >= env->app.layout.sidebar.y &&
	    y < env->app.layout.sidebar.y + env->app.layout.sidebar.height)
		return FM_TOUCH_SIDEBAR;

	/* Content scrolls. */
	if (x >= env->app.layout.content.x &&
	    x < env->app.layout.content.x + env->app.layout.content.width &&
	    y >= env->app.layout.content.y &&
	    y < env->app.layout.content.y + env->app.layout.content.height)
		return FM_TOUCH_CONTENT;

	/* Anything else is clicked. */
	return FM_TOUCH_OTHER;
}

/* Delivers one synthetic pointer event from touch.c directly to fm_ui_event, matching main_touch_pointer. */
static void
env_touch_pointer(
	struct test_env *env,
	const struct fm_touch_pointer *made)
{
	struct fm_event event;

	/* Converts the touch pointer event into an fm_event without passing through fm_panes_event. */
	memset(&event, 0, sizeof(event));
	event.type = FM_EVENT_MOTION;
	event.x = made->x;
	event.y = made->y;
	event.time = made->time;
	if (made->kind != FM_TOUCH_POINTER_MOTION) {
		event.type = FM_EVENT_BUTTON;
		event.button = FM_BUTTON_LEFT;
		if (made->button == FM_TOUCH_RIGHT)
			event.button = FM_BUTTON_RIGHT;
		event.pressed = 0;
		if (made->kind == FM_TOUCH_POINTER_PRESS)
			event.pressed = 1;
		event.serial = made->serial;
	}

	/* Hands the synthetic pointer event straight to Files' UI dispatcher. */
	env->pointer_x = made->x;
	env->pointer_y = made->y;
	fm_ui_event(&env->app, &event);
}

/* Runs one touch round in the exact order of main.c's main_touch_round. */
static void
env_touch_round(
	struct test_env *env,
	struct fm_touch_event *events,
	unsigned count,
	uint64_t now_us,
	int use_panes)
{
	struct fm_touch_pointer made;
	struct fm_touch_event cancel;
	struct fm_touch_event *event;
	struct fm_touch_area area;
	struct fm_tab *tab;
	unsigned index;
	unsigned which;
	unsigned pane;
	unsigned pane_flags;
	int scrolls;
	int scroll;
	int moved;
	int taken;

	/* Updates the scrolled content and sidebar areas for touch.c. */
	tab = fm_ui_tab(&env->app);
	area.token = tab;
	area.scroll = tab->scroll;
	area.largest = env->app.layout.content_height - env->app.layout.content.height;
	area.height = env->app.layout.content.height;
	fm_touch_layout(&env->touch, FM_TOUCH_CONTENT, &area);

	/* Updates the sidebar scroll area. */
	area.token = &env->app.places;
	area.scroll = env->app.sidebar_scroll;
	area.largest = env->app.layout.sidebar_height - env->app.layout.sidebar.height;
	area.height = env->app.layout.sidebar.height;
	fm_touch_layout(&env->touch, FM_TOUCH_SIDEBAR, &area);

	/* Feeds each touch event through fm_panes_touch and then fm_touch_event. */
	for (index = 0U; index < count; index++) {
		event = &events[index];
		scrolls = 0;
		if (event->type == FM_TOUCH_DOWN) {
			event->area = env_touch_area(env, (int)event->x, (int)event->y);
			if (event->area == FM_TOUCH_CONTENT || event->area == FM_TOUCH_SIDEBAR)
				scrolls = 1;
		}
		if (event->type == FM_TOUCH_PAD)
			event->area = env_touch_area(env, env->pointer_x, env->pointer_y);
		if (use_panes != 0) {
			pane = fm_panes_touch(&env->app, event, scrolls);
			if ((pane & FM_PANES_STOLE) != 0U) {
				memset(&cancel, 0, sizeof(cancel));
				cancel.type = FM_TOUCH_CANCEL;
				cancel.id = -1;
				cancel.arrival = event->arrival;
				fm_touch_event(&env->touch, &cancel);
			}
			if ((pane & FM_PANES_TOOK) != 0U)
				continue;
		}
		fm_touch_event(&env->touch, event);
	}

	/* Advances touch and pane timers at the supplied synthetic timestamp. */
	(void)fm_touch_tick(&env->touch, now_us);
	if (use_panes != 0) {
		pane_flags = pn_tick(&env->app.panes, NULL, now_us);
		if ((pane_flags & PN_WHOLE) != 0U)
			env->app.dirty = 1;
	}

	/* Applies any scroll offset produced by touch.c. */
	moved = fm_touch_scroll(&env->touch, &which, &scroll);
	if (moved != 0 && which == FM_TOUCH_CONTENT) {
		tab->scroll = scroll;
		env->app.dirty = 1;
		fm_scrollbar_moved(&env->app);
	} else if (moved != 0 && which == FM_TOUCH_SIDEBAR) {
		env->app.sidebar_scroll = scroll;
		env->app.dirty = 1;
	}

	/* Dispatches all synthetic pointer events produced by touch.c. */
	for (;;) {
		taken = fm_touch_take_pointer(&env->touch, &made);
		if (taken == 0)
			break;
		env_touch_pointer(env, &made);
	}
}

/* Builds a pointer motion fm_event. */
static struct fm_event
make_motion(
	int x,
	int y,
	uint64_t time_ms)
{
	struct fm_event ev;

	/* Populates motion fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_MOTION;
	ev.x = x;
	ev.y = y;
	ev.time = time_ms;
	return ev;
}

/* Builds a pointer button fm_event. */
static struct fm_event
make_button(
	uint32_t button,
	int pressed,
	int x,
	int y,
	uint64_t time_ms)
{
	struct fm_event ev;

	/* Populates button fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_BUTTON;
	ev.button = button;
	ev.pressed = pressed;
	ev.x = x;
	ev.y = y;
	ev.time = time_ms;
	return ev;
}

/* Builds a pointer leave fm_event. */
static struct fm_event
make_leave(
	uint64_t time_ms)
{
	struct fm_event ev;

	/* Populates leave fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_LEAVE;
	ev.time = time_ms;
	return ev;
}

/* Builds a key press or release fm_event. */
static struct fm_event
make_key(
	uint32_t key,
	int pressed,
	uint64_t time_ms)
{
	struct fm_event ev;

	/* Populates key fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_KEY;
	ev.key = key;
	ev.pressed = pressed;
	ev.time = time_ms;
	return ev;
}

/* Builds a committed text fm_event for inline rename. */
static struct fm_event
make_text(
	const char *text,
	uint64_t time_ms)
{
	struct fm_event ev;

	/* Populates text commit fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_TEXT;
	snprintf(ev.text, sizeof(ev.text), "%s", text);
	ev.time = time_ms;
	return ev;
}

/* Builds an external drop enter fm_event. */
static struct fm_event
make_drop_enter(
	int x,
	int y,
	uint64_t time_ms)
{
	struct fm_event ev;

	/* Populates external URI drop enter fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_DROP_ENTER;
	ev.x = x;
	ev.y = y;
	ev.focused = 1;
	ev.time = time_ms;
	return ev;
}

/* Builds an external drop leave fm_event. */
static struct fm_event
make_drop_leave(
	uint64_t time_ms)
{
	struct fm_event ev;

	/* Populates drop leave fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_DROP_LEAVE;
	ev.time = time_ms;
	return ev;
}

/* Builds a touch down event at arrival_us. */
static struct fm_touch_event
make_touch_down(
	int32_t id,
	float x,
	float y,
	uint64_t arrival_us)
{
	struct fm_touch_event ev;

	/* Populates touch down fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_TOUCH_DOWN;
	ev.id = id;
	ev.x = x;
	ev.y = y;
	ev.time = (uint32_t)(arrival_us / 1000ULL);
	ev.arrival = arrival_us;
	return ev;
}

/* Builds a touch motion event at arrival_us. */
static struct fm_touch_event
make_touch_motion(
	int32_t id,
	float x,
	float y,
	uint64_t arrival_us)
{
	struct fm_touch_event ev;

	/* Populates touch motion fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_TOUCH_MOTION;
	ev.id = id;
	ev.x = x;
	ev.y = y;
	ev.time = (uint32_t)(arrival_us / 1000ULL);
	ev.arrival = arrival_us;
	return ev;
}

/* Builds a touch up event at arrival_us. */
static struct fm_touch_event
make_touch_up(
	int32_t id,
	uint64_t arrival_us)
{
	struct fm_touch_event ev;

	/* Populates touch up fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_TOUCH_UP;
	ev.id = id;
	ev.time = (uint32_t)(arrival_us / 1000ULL);
	ev.arrival = arrival_us;
	return ev;
}

/* Builds a compositor touch cancel event at arrival_us. */
static struct fm_touch_event
make_touch_cancel(
	uint64_t arrival_us)
{
	struct fm_touch_event ev;

	/* Populates touch cancel fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_TOUCH_CANCEL;
	ev.id = -1;
	ev.arrival = arrival_us;
	return ev;
}

/* Builds a touchpad scroll motion event at arrival_us. */
static struct fm_touch_event
make_touch_pad(
	float dy,
	uint64_t arrival_us)
{
	struct fm_touch_event ev;

	/* Populates touchpad scroll fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_TOUCH_PAD;
	ev.y = dy;
	ev.time = (uint32_t)(arrival_us / 1000ULL);
	ev.arrival = arrival_us;
	return ev;
}

/* Builds a touchpad scroll stop event at arrival_us. */
static struct fm_touch_event
make_touch_pad_stop(
	uint64_t arrival_us)
{
	struct fm_touch_event ev;

	/* Populates touchpad stop fields. */
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_TOUCH_PAD_STOP;
	ev.time = (uint32_t)(arrival_us / 1000ULL);
	ev.arrival = arrival_us;
	return ev;
}

/* Tells whether two kl_rect values have identical coordinates and sizes. */
static int
rect_equal(
	const struct kl_rect *a,
	const struct kl_rect *b)
{
	/* Compares each field individually. */
	if (a->x != b->x)
		return 0;
	if (a->y != b->y)
		return 0;
	if (a->width != b->width)
		return 0;
	if (a->height != b->height)
		return 0;

	/* Rectangles match. */
	return 1;
}

/* Finds the last recorded hit of a given kind (and index when index >= 0). */
static int
find_hit(
	const struct fm_app *app,
	unsigned kind,
	int index,
	struct kl_rect *rect)
{
	int i;

	/* Scans from newest hit to oldest. */
	for (i = app->hit_count - 1; i >= 0; i--) {
		if (app->hits[i].kind != kind)
			continue;
		if (index >= 0 && app->hits[i].index != index)
			continue;
		*rect = app->hits[i].rect;
		return 1;
	}

	/* Hit not found. */
	return 0;
}

/* Writes a text string to path, returning 0 or -1 on error. */
static int
write_text_file(
	const char *path,
	const char *content)
{
	FILE *fp;
	size_t len;
	size_t written;

	/* Opens and writes the file atomically for host tests. */
	fp = fopen(path, "wb");
	if (fp == NULL)
		return -1;
	len = strlen(content);
	written = fwrite(content, 1U, len, fp);
	if (fclose(fp) != 0 || written != len)
		return -1;

	/* Succeeded: file written. */
	return 0;
}

/* Reads up to capacity-1 bytes from path into buffer, NUL-terminated. */
static int
read_text_file(
	const char *path,
	char *buffer,
	size_t capacity)
{
	FILE *fp;
	size_t got;

	/* Opens and reads the file into buffer. */
	fp = fopen(path, "rb");
	if (fp == NULL)
		return -1;
	got = fread(buffer, 1U, capacity - 1U, fp);
	buffer[got] = '\0';
	(void)fclose(fp);

	/* Succeeded: file read. */
	return 0;
}

/* Group 1: verifies untouched pixel SHA-256 identity across 1120/800/856, opaque/glass, and all views. */
static void
test_group1_pixels(
	struct kl_text *text,
	const char *root,
	const char *folder)
{
	char home[FM_PATH_MAX];
	char hex[65];
	char label[128];
	uint32_t *copy;
	size_t count;
	size_t i;
	int match;
	int error;

	/* Uses a clean home with no saved settings. */
	snprintf(home, sizeof(home), "%s/home-g1", root);
	(void)setup_home(home);
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g1_env_init", error == 0);
	if (error != 0)
		return;

	/* Renders each baseline configuration and compares SHA-256 against pre-change digests. */
	count = sizeof(pixel_baselines) / sizeof(pixel_baselines[0]);
	for (i = 0U; i < count; i++) {
		error = env_resize(&test_main_env, pixel_baselines[i].width, TEST_HEIGHT);
		check("g1_resize", error == 0);
		test_main_env.app.glass = pixel_baselines[i].glass;
		test_main_env.app.view = FM_VIEW_ICONS;
		if (pixel_baselines[i].mode == 1)
			test_main_env.app.view = FM_VIEW_LIST;
		test_main_env.app.show_sidebar = 1;
		if (pixel_baselines[i].mode == 3)
			test_main_env.app.show_sidebar = 0;
		test_main_env.app.show_preview = 0;
		if (pixel_baselines[i].mode == 2)
			test_main_env.app.show_preview = 1;
		test_main_env.app.wall = TEST_WALL_TIME;
		test_main_env.app.now = 1000000ULL;
		test_main_env.app.dirty = 1;
		test_main_env.app.damage_pending = 0;
		test_main_env.app.hover_kind = FM_HIT_NONE;
		test_main_env.app.hover_index = -1;
		memset(test_main_env.pixels, 0, (size_t)pixel_baselines[i].width * (size_t)TEST_HEIGHT * sizeof(uint32_t));
		fm_ui_draw(&test_main_env.app, &test_main_env.canvas);
		hash_pixels(test_main_env.pixels, (size_t)pixel_baselines[i].width * (size_t)TEST_HEIGHT, hex);
		printf("PIXEL w=%d glass=%d mode=%s sidebar=%d card=%d preview=%d sha256=%s\n",
		       pixel_baselines[i].width,
		       pixel_baselines[i].glass,
		       pixel_baselines[i].mode_name,
		       test_main_env.app.layout.sidebar.width,
		       test_main_env.app.layout.card.width,
		       test_main_env.app.layout.preview.width,
		       hex);

		/* Verifies expected sidebar width for every case. */
		snprintf(label, sizeof(label), "g1_sidebar_w%d_g%d_%s",
			 pixel_baselines[i].width,
			 pixel_baselines[i].glass,
			 pixel_baselines[i].mode_name);
		check(label, test_main_env.app.layout.sidebar.width == pixel_baselines[i].expected_sidebar);

		/* Verifies exact pre-change pixel identity for all non-shrinking cases. */
		if (pixel_baselines[i].match_before != 0) {
			match = strcmp(hex, pixel_baselines[i].sha256);
			snprintf(label, sizeof(label), "g1_sha256_w%d_g%d_%s",
				 pixel_baselines[i].width,
				 pixel_baselines[i].glass,
				 pixel_baselines[i].mode_name);
			check(label, match == 0);
		} else {
			/* On 800+preview where sidebar shrinks to 180, verifies fm_panes_draw paints zero pixels when untouched. */
			copy = malloc((size_t)pixel_baselines[i].width * (size_t)TEST_HEIGHT * sizeof(uint32_t));
			check("g1_copy_alloc", copy != NULL);
			if (copy != NULL) {
				memcpy(copy, test_main_env.pixels, (size_t)pixel_baselines[i].width * (size_t)TEST_HEIGHT * sizeof(uint32_t));
				fm_panes_draw(&test_main_env.app, &test_main_env.canvas);
				match = memcmp(copy, test_main_env.pixels, (size_t)pixel_baselines[i].width * (size_t)TEST_HEIGHT * sizeof(uint32_t));
				snprintf(label, sizeof(label), "g1_untouched_no_paint_w%d_g%d_%s",
					 pixel_baselines[i].width,
					 pixel_baselines[i].glass,
					 pixel_baselines[i].mode_name);
				check(label, match == 0);
				free(copy);
			}
		}
	}

	/* Cleans up group 1. */
	env_release(&test_main_env);
}

/* Group 2: verifies mouse resize 212->360, 212->180, double click->212, fm_ui_panels, shrink 500->restore, preview toggle. */
static void
test_group2_resize(
	struct kl_text *text,
	const char *root,
	const char *folder)
{
	struct fm_panel panels[FM_PANELS];
	struct fm_event ev;
	char home[FM_PATH_MAX];
	size_t panel_count;
	int error;

	/* Initializes a fresh opaque 1120x720 window. */
	snprintf(home, sizeof(home), "%s/home-g2", root);
	(void)setup_home(home);
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g2_env_init", error == 0);
	if (error != 0)
		return;
	(void)env_draw(&test_main_env, 1000ULL, 5000ULL);
	check("g2_initial_width", test_main_env.app.layout.sidebar.width == 212);

	/* Drags 212 -> 360 (overshooting right to confirm clamping at 360). */
	ev = make_button(FM_BUTTON_LEFT, 1, 217, 200, 1000ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_motion(420, 200, 1020ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 1020000ULL, 1025000ULL);
	ev = make_button(FM_BUTTON_LEFT, 0, 420, 200, 1040ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 1040000ULL, 1045000ULL);
	check("g2_drag_to_360", test_main_env.app.layout.sidebar.width == 360);
	check("g2_card_at_360", test_main_env.app.layout.card.x == 370 && test_main_env.app.layout.card.width == 750);
	panel_count = fm_ui_panels(&test_main_env.app, panels, FM_PANELS);
	check("g2_panels_360_count", panel_count == 2U);
	check("g2_panels_360_sidebar", rect_equal(&panels[0].rect, &test_main_env.app.layout.sidebar));
	check("g2_panels_360_card", rect_equal(&panels[1].rect, &test_main_env.app.layout.card));
	check("g2_panels_360_radius", panels[0].radius == 16 && panels[1].radius == 16);

	/* Double clicks on the gap at 365 to reset back to 212. */
	ev = make_button(FM_BUTTON_LEFT, 1, 365, 200, 2000ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_button(FM_BUTTON_LEFT, 0, 365, 200, 2020ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_button(FM_BUTTON_LEFT, 1, 365, 200, 2120ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_button(FM_BUTTON_LEFT, 0, 365, 200, 2140ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 2140000ULL, 2145000ULL);
	check("g2_dblclick_reset_212", test_main_env.app.layout.sidebar.width == 212);
	check("g2_dblclick_chosen_zero", test_main_env.app.panes.panes[0].chosen == 0);

	/* Drags 212 -> 180 (overshooting left to confirm clamping at 180). */
	ev = make_button(FM_BUTTON_LEFT, 1, 217, 200, 3000ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_motion(120, 200, 3020ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 3020000ULL, 3025000ULL);
	ev = make_button(FM_BUTTON_LEFT, 0, 120, 200, 3040ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 3040000ULL, 3045000ULL);
	check("g2_drag_to_180", test_main_env.app.layout.sidebar.width == 180);
	check("g2_card_at_180", test_main_env.app.layout.card.x == 190 && test_main_env.app.layout.card.width == 930);
	panel_count = fm_ui_panels(&test_main_env.app, panels, FM_PANELS);
	check("g2_panels_180_sidebar", panel_count == 2U && rect_equal(&panels[0].rect, &test_main_env.app.layout.sidebar));
	check("g2_panels_180_card", panel_count == 2U && rect_equal(&panels[1].rect, &test_main_env.app.layout.card));

	/* Drags from 180 to 300 and tests shrinking window to 500 and restoring to 1120. */
	ev = make_button(FM_BUTTON_LEFT, 1, 185, 200, 4000ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_motion(305, 200, 4020ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_button(FM_BUTTON_LEFT, 0, 305, 200, 4040ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 4040000ULL, 4045000ULL);
	check("g2_drag_to_300", test_main_env.app.layout.sidebar.width == 300);

	/* Shrinks to 500: sidebar shrinks to 180, chosen stays 300. */
	fm_panes_cancel(&test_main_env.app);
	(void)env_resize(&test_main_env, 500, TEST_HEIGHT);
	(void)env_draw(&test_main_env, 4100000ULL, 4105000ULL);
	check("g2_shrink_500_now_180", test_main_env.app.layout.sidebar.width == 180);
	check("g2_shrink_500_chosen_300", test_main_env.app.panes.panes[0].chosen == 300);

	/* Restores to 1120: sidebar returns to chosen 300. */
	fm_panes_cancel(&test_main_env.app);
	(void)env_resize(&test_main_env, TEST_WIDTH, TEST_HEIGHT);
	(void)env_draw(&test_main_env, 4200000ULL, 4205000ULL);
	check("g2_restore_1120_300", test_main_env.app.layout.sidebar.width == 300);

	/* Toggles preview on and off: chosen stays 300 and panels match all 3 cards. */
	test_main_env.app.show_preview = 1;
	test_main_env.app.dirty = 1;
	(void)env_draw(&test_main_env, 4300000ULL, 4305000ULL);
	check("g2_preview_on_keeps_300", test_main_env.app.layout.sidebar.width == 300);
	check("g2_preview_on_chosen_300", test_main_env.app.panes.panes[0].chosen == 300);
	check("g2_preview_width_264", test_main_env.app.layout.preview.width == 264);
	panel_count = fm_ui_panels(&test_main_env.app, panels, FM_PANELS);
	check("g2_panels_preview_count", panel_count == 3U);
	check("g2_panels_preview_sidebar", rect_equal(&panels[0].rect, &test_main_env.app.layout.sidebar));
	check("g2_panels_preview_card", rect_equal(&panels[1].rect, &test_main_env.app.layout.card));
	check("g2_panels_preview_pane", rect_equal(&panels[2].rect, &test_main_env.app.layout.preview));

	/* Toggles preview off: chosen and sidebar stay 300. */
	test_main_env.app.show_preview = 0;
	test_main_env.app.dirty = 1;
	(void)env_draw(&test_main_env, 4400000ULL, 4405000ULL);
	check("g2_preview_off_keeps_300", test_main_env.app.layout.sidebar.width == 300);
	check("g2_preview_off_chosen_300", test_main_env.app.panes.panes[0].chosen == 300);

	/* Verifies glass look uses gap 8 and matching fm_ui_panels. */
	test_main_env.app.glass = 1;
	test_main_env.app.dirty = 1;
	(void)env_draw(&test_main_env, 4500000ULL, 4505000ULL);
	check("g2_glass_gap_8", test_main_env.app.layout.card.x == 308);
	panel_count = fm_ui_panels(&test_main_env.app, panels, FM_PANELS);
	check("g2_glass_panels_match", panel_count == 2U &&
	      rect_equal(&panels[0].rect, &test_main_env.app.layout.sidebar) &&
	      rect_equal(&panels[1].rect, &test_main_env.app.layout.card));

	/* Cleans up group 2. */
	env_release(&test_main_env);
}

/* Group 3: verifies non-interference with list column drag, item drag, rubber band, drop, scrollbar, and reverse. */
static void
test_group3_no_conflict(
	struct kl_text *text,
	const char *root,
	const char *folder)
{
	struct kl_rect hit;
	struct fm_event ev;
	struct fm_tab *tab;
	struct fm_tab *ref_tab;
	uint64_t bytes;
	char home[FM_PATH_MAX];
	int found;
	int saved_col_kind;
	int ref_col_kind;
	int ref_scroll;
	int ref_selected;
	int cur_selected;
	int sb_x;
	int sb_y0;
	int sb_y1;
	int cx;
	int cy;
	int ix;
	int iy;
	int bx0;
	int by0;
	int i;
	int error;

	/* Sets up paired main (with panes) and reference (without panes) environments. */
	snprintf(home, sizeof(home), "%s/home-g3", root);
	(void)setup_home(home);
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g3_main_init", error == 0);
	error = env_init(&test_ref_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g3_ref_init", error == 0);
	if (error != 0) {
		env_release(&test_main_env);
		return;
	}

	/* 3a. List column edge drag crosses the sidebar gap without resizing the sidebar. */
	test_main_env.app.view = FM_VIEW_LIST;
	test_ref_env.app.view = FM_VIEW_LIST;
	(void)env_draw(&test_main_env, 1000ULL, 5000ULL);
	(void)env_draw(&test_ref_env, 1000ULL, 5000ULL);
	found = find_hit(&test_main_env.app, FM_HIT_COLUMN_EDGE, FM_COLUMN_KIND, &hit);
	check("g3a_col_edge_hit", found != 0);
	if (found != 0) {
		cx = hit.x + hit.width / 2;
		cy = hit.y + hit.height / 2;
		ev = make_motion(cx, cy, 1000ULL);
		env_window_event(&test_main_env, &ev, 1);
		env_window_event(&test_ref_env, &ev, 0);
		ev = make_button(FM_BUTTON_LEFT, 1, cx, cy, 1010ULL);
		env_window_event(&test_main_env, &ev, 1);
		env_window_event(&test_ref_env, &ev, 0);
		ev = make_motion(217, cy, 1020ULL);
		env_window_event(&test_main_env, &ev, 1);
		env_window_event(&test_ref_env, &ev, 0);
		ev = make_motion(cx - 40, cy, 1030ULL);
		env_window_event(&test_main_env, &ev, 1);
		env_window_event(&test_ref_env, &ev, 0);
		ev = make_button(FM_BUTTON_LEFT, 0, cx - 40, cy, 1040ULL);
		env_window_event(&test_main_env, &ev, 1);
		env_window_event(&test_ref_env, &ev, 0);
		(void)env_draw(&test_main_env, 1040000ULL, 1045000ULL);
		(void)env_draw(&test_ref_env, 1040000ULL, 1045000ULL);
		saved_col_kind = test_main_env.app.column_widths[FM_COLUMN_KIND];
		ref_col_kind = test_ref_env.app.column_widths[FM_COLUMN_KIND];
		check("g3a_col_matches_ref", saved_col_kind == ref_col_kind && saved_col_kind > 0);
		check("g3a_sidebar_unchanged", test_main_env.app.layout.sidebar.width == 212);
	}

	/* 3b. Dragging a file across the gap and releasing over the gap leaves sidebar unchanged. */
	found = find_hit(&test_main_env.app, FM_HIT_ITEM, 0, &hit);
	check("g3b_item_hit", found != 0);
	if (found != 0) {
		ix = hit.x + 80;
		iy = hit.y + hit.height / 2;
		ev = make_button(FM_BUTTON_LEFT, 1, ix, iy, 2000ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_motion(ix + 20, iy, 2010ULL);
		env_window_event(&test_main_env, &ev, 1);
		check("g3b_drag_started", test_main_env.app.drag != 0);
		ev = make_motion(217, iy, 2020ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_motion(120, iy, 2030ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_motion(217, iy, 2040ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_button(FM_BUTTON_LEFT, 0, 217, iy, 2050ULL);
		env_window_event(&test_main_env, &ev, 1);
		(void)env_draw(&test_main_env, 2050000ULL, 2055000ULL);
		check("g3b_drag_ended", test_main_env.app.drag == 0 && test_main_env.app.pressing == 0);
		check("g3b_sidebar_unchanged", test_main_env.app.layout.sidebar.width == 212);
	}

	/* 3c. Active app.pressing blocks pane grab even when buttons_held is 0 (e.g. pointer press from touch). */
	test_main_env.app.pressing = 1;
	ev = make_button(FM_BUTTON_LEFT, 1, 217, 200, 2500ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_motion(310, 200, 2520ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_button(FM_BUTTON_LEFT, 0, 310, 200, 2540ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 2540000ULL, 2545000ULL);
	check("g3c_pressing_blocks_pane", test_main_env.app.layout.sidebar.width == 212 && test_main_env.app.panes.dragging == 0);

	/* 3d. Rubber band selection in icon view crossing the gap matches reference and keeps sidebar 212. */
	test_main_env.app.view = FM_VIEW_ICONS;
	test_ref_env.app.view = FM_VIEW_ICONS;
	test_main_env.app.dirty = 1;
	test_ref_env.app.dirty = 1;
	(void)env_draw(&test_main_env, 3000000ULL, 3005000ULL);
	(void)env_draw(&test_ref_env, 3000000ULL, 3005000ULL);
	bx0 = test_main_env.app.layout.items.x + test_main_env.app.layout.items.width - 8;
	by0 = test_main_env.app.layout.items.y + 8;
	ev = make_button(FM_BUTTON_LEFT, 1, bx0, by0, 3010ULL);
	env_window_event(&test_main_env, &ev, 1);
	env_window_event(&test_ref_env, &ev, 0);
	ev = make_motion(217, by0 + 180, 3020ULL);
	env_window_event(&test_main_env, &ev, 1);
	env_window_event(&test_ref_env, &ev, 0);
	ev = make_button(FM_BUTTON_LEFT, 0, 217, by0 + 180, 3030ULL);
	env_window_event(&test_main_env, &ev, 1);
	env_window_event(&test_ref_env, &ev, 0);
	(void)env_draw(&test_main_env, 3030000ULL, 3035000ULL);
	(void)env_draw(&test_ref_env, 3030000ULL, 3035000ULL);
	tab = fm_ui_tab(&test_main_env.app);
	ref_tab = fm_ui_tab(&test_ref_env.app);
	cur_selected = (int)fm_select_count(tab, &bytes);
	ref_selected = (int)fm_select_count(ref_tab, &bytes);
	check("g3d_band_matches_ref", cur_selected == ref_selected && cur_selected > 0);
	check("g3d_sidebar_unchanged", test_main_env.app.layout.sidebar.width == 212);

	/* 3e. Incoming external drop blocks pane resizing until drop leaves. */
	ev = make_drop_enter(400, 200, 3500ULL);
	env_window_event(&test_main_env, &ev, 1);
	check("g3e_drop_active", test_main_env.app.drop_active != 0);
	ev = make_button(FM_BUTTON_LEFT, 1, 217, 200, 3510ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_motion(320, 200, 3520ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_button(FM_BUTTON_LEFT, 0, 320, 200, 3530ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_drop_leave(3540ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 3540000ULL, 3545000ULL);
	check("g3e_drop_blocks_pane", test_main_env.app.layout.sidebar.width == 212);

	/* 3f. Scrollbar thumb drag crossing the gap scrolls identically and leaves sidebar 212. */
	test_main_env.app.view = FM_VIEW_LIST;
	test_ref_env.app.view = FM_VIEW_LIST;
	fm_ui_tab(&test_main_env.app)->scroll = 0;
	fm_ui_tab(&test_ref_env.app)->scroll = 0;
	test_main_env.app.dirty = 1;
	test_ref_env.app.dirty = 1;
	(void)env_draw(&test_main_env, 4000000ULL, 4005000ULL);
	(void)env_draw(&test_ref_env, 4000000ULL, 4005000ULL);
	sb_x = test_main_env.app.layout.content.x + test_main_env.app.layout.content.width - 5;
	sb_y0 = test_main_env.app.layout.content.y + 40;
	sb_y1 = test_main_env.app.layout.content.y + 240;

	/* Runs reference scrollbar drag without panes first (ui-scrollbar.c holds one static bar). */
	ev = make_motion(sb_x, sb_y0, 4010ULL);
	env_window_event(&test_ref_env, &ev, 0);
	ev = make_button(FM_BUTTON_LEFT, 1, sb_x, sb_y0, 4020ULL);
	env_window_event(&test_ref_env, &ev, 0);
	ev = make_motion(217, sb_y1, 4030ULL);
	env_window_event(&test_ref_env, &ev, 0);
	ev = make_button(FM_BUTTON_LEFT, 0, 217, sb_y1, 4040ULL);
	env_window_event(&test_ref_env, &ev, 0);
	ref_scroll = fm_ui_tab(&test_ref_env.app)->scroll;

	/* Runs identical scrollbar drag with panes enabled. */
	ev = make_motion(sb_x, sb_y0, 4110ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_button(FM_BUTTON_LEFT, 1, sb_x, sb_y0, 4120ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_motion(217, sb_y1, 4130ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_button(FM_BUTTON_LEFT, 0, 217, sb_y1, 4140ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 4140000ULL, 4145000ULL);
	check("g3f_scrollbar_matches_ref", fm_ui_tab(&test_main_env.app)->scroll == ref_scroll && ref_scroll > 0);
	check("g3f_sidebar_unchanged", test_main_env.app.layout.sidebar.width == 212);

	/* 3g. Reverse: dragging the gap clears hover on grab and leaves selection, column widths, and hover untouched during drag. */
	tab = fm_ui_tab(&test_main_env.app);
	tab->scroll = 0;
	fm_select_only(tab, 2);
	test_main_env.app.dirty = 1;
	(void)env_draw(&test_main_env, 5000000ULL, 5005000ULL);
	saved_col_kind = test_main_env.app.column_widths[FM_COLUMN_KIND];

	/* Hovers a sidebar place so hover_kind is FM_HIT_PLACE before grabbing the gap. */
	found = find_hit(&test_main_env.app, FM_HIT_PLACE, 0, &hit);
	check("g3g_place_hit", found != 0);
	if (found != 0) {
		ev = make_motion(hit.x + 20, hit.y + 10, 5010ULL);
		env_window_event(&test_main_env, &ev, 1);
		check("g3g_place_hovered", test_main_env.app.hover_kind == FM_HIT_PLACE);

		/* Grabs the gap directly and checks that grab immediately cleared hover via leave. */
		ev = make_button(FM_BUTTON_LEFT, 1, 217, hit.y + 10, 5020ULL);
		env_window_event(&test_main_env, &ev, 1);
		check("g3g_grab_cleared_hover", test_main_env.app.hover_kind == FM_HIT_NONE && test_main_env.app.hover_index == -1);

		/* Drags over the list and back over the sidebar without changing selection, column width, or hover. */
		ev = make_motion(320, 120, 5030ULL);
		env_window_event(&test_main_env, &ev, 1);
		(void)env_draw(&test_main_env, 5030000ULL, 5035000ULL);
		ev = make_motion(180, hit.y + 10, 5040ULL);
		env_window_event(&test_main_env, &ev, 1);
		(void)env_draw(&test_main_env, 5040000ULL, 5045000ULL);
		check("g3g_drag_no_hover", test_main_env.app.hover_kind == FM_HIT_NONE);
		check("g3g_drag_selection_kept", fm_select_count(tab, &bytes) == 1U && tab->listing.entries[2].selected != 0);
		check("g3g_drag_col_kept", test_main_env.app.column_widths[FM_COLUMN_KIND] == saved_col_kind);

		/* Releases inside the window over a sidebar place and checks that hover motion was sent. */
		ev = make_button(FM_BUTTON_LEFT, 0, 100, hit.y + 10, 5050ULL);
		env_window_event(&test_main_env, &ev, 1);
		check("g3g_release_restored_hover", test_main_env.app.pointer_inside != 0 && test_main_env.app.pointer_x == 100);
		(void)env_draw(&test_main_env, 5050000ULL, 5055000ULL);
		check("g3g_width_changed", test_main_env.app.layout.sidebar.width != 212);

		/* Releases after FM_EVENT_LEAVE: synthetic motion must not mark pointer_inside. */
		i = test_main_env.app.layout.sidebar.width + 5;
		ev = make_button(FM_BUTTON_LEFT, 1, i, 200, 6000ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_leave(6010ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_button(FM_BUTTON_LEFT, 0, i + 20, 200, 6020ULL);
		env_window_event(&test_main_env, &ev, 1);
		check("g3g_release_outside_no_hover", test_main_env.app.pointer_inside == 0);
	}

	/* Cleans up group 3. */
	env_release(&test_ref_env);
	env_release(&test_main_env);
}

/* Group 4: verifies touch vertical scroll, horizontal resize, (7,3), 500ms long press, header/tab/section gap_only, cancel+tap, and touch-pointer bypass. */
static void
test_group4_touch(
	struct kl_text *text,
	const char *root,
	const char *folder)
{
	struct fm_touch_event batch[4];
	struct kl_rect hit;
	struct fm_tab *tab;
	struct fm_location loc;
	char home[FM_PATH_MAX];
	uint64_t t;
	int ref_scroll;
	int got_scroll;
	int before_scroll;
	int found;
	int step;
	int error;

	/* Sets up list view (60 files) in both main and reference environments. */
	snprintf(home, sizeof(home), "%s/home-g4", root);
	(void)setup_home(home);
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g4_main_init", error == 0);
	error = env_init(&test_ref_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g4_ref_init", error == 0);
	if (error != 0) {
		env_release(&test_main_env);
		return;
	}
	test_main_env.app.view = FM_VIEW_LIST;
	test_ref_env.app.view = FM_VIEW_LIST;
	(void)env_draw(&test_main_env, 1000ULL, 5000ULL);
	(void)env_draw(&test_ref_env, 1000ULL, 5000ULL);

	/* 4a. Vertical finger swipe 10 units outside the gap (x=232) scrolls identically to without panes. */
	t = 1000000ULL;
	batch[0] = make_touch_down(1, 232.0f, 400.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	env_touch_round(&test_ref_env, batch, 1U, t, 0);
	for (step = 1; step <= 10; step++) {
		t += 16000ULL;
		batch[0] = make_touch_motion(1, 232.0f, 400.0f - (float)(step * 15), t);
		env_touch_round(&test_main_env, batch, 1U, t, 1);
		env_touch_round(&test_ref_env, batch, 1U, t, 0);
	}
	t += 16000ULL;
	batch[0] = make_touch_up(1, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	env_touch_round(&test_ref_env, batch, 1U, t, 0);
	got_scroll = fm_ui_tab(&test_main_env.app)->scroll;
	ref_scroll = fm_ui_tab(&test_ref_env.app)->scroll;
	check("g4a_vert_scroll_matches_ref", got_scroll == ref_scroll && got_scroll > 0);
	check("g4a_vert_sidebar_212", test_main_env.app.layout.sidebar.width == 212);

	/* Lets any glide settle before the horizontal test (resets scroll to 0). */
	t += 2000000ULL;
	fm_ui_tab(&test_main_env.app)->scroll = 0;
	test_main_env.app.dirty = 1;
	(void)env_draw(&test_main_env, t, t + 4000ULL);

	/* 4b. Horizontal swipe 10 units outside the gap steals from touch scroll and resizes sidebar. */
	t += 50000ULL;
	before_scroll = fm_ui_tab(&test_main_env.app)->scroll;
	batch[0] = make_touch_down(2, 232.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 16000ULL;
	batch[0] = make_touch_motion(2, 240.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 16000ULL;
	batch[0] = make_touch_motion(2, 292.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	(void)env_draw(&test_main_env, t, t + 4000ULL);
	t += 16000ULL;
	batch[0] = make_touch_up(2, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	(void)env_draw(&test_main_env, t, t + 4000ULL);
	check("g4b_horiz_resizes_272", test_main_env.app.layout.sidebar.width == 272);
	check("g4b_horiz_no_scroll", fm_ui_tab(&test_main_env.app)->scroll == before_scroll);

	/* Verifies FM_TOUCH_CANCEL cleared touch.c on steal: waiting 600 ms must not trigger a leaked long press. */
	t += 600000ULL;
	env_touch_round(&test_main_env, NULL, 0U, t, 1);
	check("g4b_steal_cleared_touch", test_main_env.touch.mode == 0U && test_main_env.touch.held == 0 && test_main_env.touch.followed == 0U);

	/* Verifies a tap right after stealing selects an item cleanly. */
	tab = fm_ui_tab(&test_main_env.app);
	fm_select_none(tab);
	found = find_hit(&test_main_env.app, FM_HIT_ITEM, 1, &hit);
	check("g4b_tap_item_hit", found != 0);
	if (found != 0) {
		t += 50000ULL;
		batch[0] = make_touch_down(3, (float)(hit.x + 80), (float)(hit.y + 14), t);
		env_touch_round(&test_main_env, batch, 1U, t, 1);
		t += 50000ULL;
		batch[0] = make_touch_up(3, t);
		env_touch_round(&test_main_env, batch, 1U, t, 1);
		check("g4b_tap_after_steal_selects", tab->listing.entries[1].selected != 0);
	}

	/* 4c. Double tap inside the gap resets width back to 212, then single (7, 3) motion resizes to 219. */
	t += 500000ULL;
	batch[0] = make_touch_down(4, 277.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 30000ULL;
	batch[0] = make_touch_up(4, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 120000ULL;
	batch[0] = make_touch_down(5, 277.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 30000ULL;
	batch[0] = make_touch_up(5, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	(void)env_draw(&test_main_env, t, t + 4000ULL);
	check("g4c_double_tap_reset_212", test_main_env.app.layout.sidebar.width == 212);

	/* Single (7, 3) motion from 10 outside the gap (x=232 -> x=239, y=303) steals and sets width 219. */
	t += 500000ULL;
	batch[0] = make_touch_down(6, 232.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 16000ULL;
	batch[0] = make_touch_motion(6, 239.0f, 303.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 16000ULL;
	batch[0] = make_touch_up(6, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	(void)env_draw(&test_main_env, t, t + 4000ULL);
	check("g4c_single_7_3_resizes_219", test_main_env.app.layout.sidebar.width == 219);

	/* Resets back to 212 before long-press test. */
	test_main_env.app.panes.panes[0].chosen = 0;
	test_main_env.app.dirty = 1;
	(void)env_draw(&test_main_env, t + 10000ULL, t + 14000ULL);
	check("g4d_reset_212", test_main_env.app.layout.sidebar.width == 212);

	/* 4d. Holding 500 ms triggers long press; moving horizontally afterward does not resize. */
	t += 500000ULL;
	batch[0] = make_touch_down(7, 232.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 510000ULL;
	env_touch_round(&test_main_env, NULL, 0U, t, 1);
	check("g4d_long_press_active", test_main_env.touch.held != 0);
	t += 20000ULL;
	batch[0] = make_touch_motion(7, 310.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 20000ULL;
	batch[0] = make_touch_up(7, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	(void)env_draw(&test_main_env, t, t + 4000ULL);
	check("g4d_after_long_press_no_resize", test_main_env.app.layout.sidebar.width == 212);

	/* 4e. Horizontal swipe from list header edge, sidebar section heading, or tab edge (scrolls=0 -> gap_only=1) never resizes. */
	found = find_hit(&test_main_env.app, FM_HIT_HEADER, FM_COLUMN_NAME, &hit);
	check("g4e_header_hit", found != 0);
	if (found != 0) {
		t += 500000ULL;
		batch[0] = make_touch_down(8, (float)(hit.x + 2), (float)(hit.y + 10), t);
		env_touch_round(&test_main_env, batch, 1U, t, 1);
		t += 16000ULL;
		batch[0] = make_touch_motion(8, (float)(hit.x + 62), (float)(hit.y + 10), t);
		env_touch_round(&test_main_env, batch, 1U, t, 1);
		t += 16000ULL;
		batch[0] = make_touch_up(8, t);
		env_touch_round(&test_main_env, batch, 1U, t, 1);
		(void)env_draw(&test_main_env, t, t + 4000ULL);
		check("g4e_header_edge_no_resize", test_main_env.app.layout.sidebar.width == 212);
	}

	/* Opens a second tab so FM_HIT_TAB starts at x=230 (inside the 32-unit finger band, scrolls=0 -> gap_only=1). */
	memset(&loc, 0, sizeof(loc));
	loc.kind = FM_LOCATION_FOLDER;
	(void)fm_path_copy(loc.path, sizeof(loc.path), folder);
	fm_tabs_new(&test_main_env.app, &loc);
	test_main_env.app.view = FM_VIEW_LIST;
	(void)env_draw(&test_main_env, t + 10000ULL, t + 14000ULL);
	found = find_hit(&test_main_env.app, FM_HIT_TAB, 0, &hit);
	check("g4e_tab_hit", found != 0 && hit.x == 230);
	if (found != 0) {
		/* Sends down+motion+up in one touch round (before main_touch_pointer drains), testing gap_only directly. */
		t += 500000ULL;
		batch[0] = make_touch_down(9, (float)(hit.x + 1), (float)(hit.y + 10), t);
		batch[1] = make_touch_motion(9, (float)(hit.x + 61), (float)(hit.y + 10), t + 16000ULL);
		batch[2] = make_touch_up(9, t + 32000ULL);
		env_touch_round(&test_main_env, batch, 3U, t + 32000ULL, 1);
		t += 32000ULL;
		(void)env_draw(&test_main_env, t, t + 4000ULL);
		check("g4e_tab_edge_gap_only_no_resize", test_main_env.app.layout.sidebar.width == 212);
	}

	/* Also tests sidebar section heading inside the 32-unit finger band (x=203, scrolls=0 -> gap_only=1). */
	found = find_hit(&test_main_env.app, FM_HIT_SECTION, FM_SECTION_FAVORITES, &hit);
	check("g4e_section_hit", found != 0);
	if (found != 0) {
		t += 500000ULL;
		batch[0] = make_touch_down(10, (float)(hit.x + hit.width - 1), (float)(hit.y + 10), t);
		batch[1] = make_touch_motion(10, (float)(hit.x + hit.width + 59), (float)(hit.y + 10), t + 16000ULL);
		batch[2] = make_touch_up(10, t + 32000ULL);
		env_touch_round(&test_main_env, batch, 3U, t + 32000ULL, 1);
		t += 32000ULL;
		(void)env_draw(&test_main_env, t, t + 4000ULL);
		check("g4e_section_edge_gap_only_no_resize", test_main_env.app.layout.sidebar.width == 212);
	}
	fm_tabs_close(&test_main_env.app, 1);
	(void)env_draw(&test_main_env, t + 10000ULL, t + 14000ULL);

	/* 4f. Compositor FM_TOUCH_CANCEL during a touch drag reverts width and leaves next tap working. */
	t += 500000ULL;
	batch[0] = make_touch_down(11, 217.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 16000ULL;
	batch[0] = make_touch_motion(11, 280.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	(void)env_draw(&test_main_env, t, t + 4000ULL);
	check("g4f_drag_moved_before_cancel", test_main_env.app.layout.sidebar.width == 275);
	t += 16000ULL;
	batch[0] = make_touch_cancel(t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	(void)env_draw(&test_main_env, t, t + 4000ULL);
	check("g4f_cancel_reverted_212", test_main_env.app.layout.sidebar.width == 212);
	tab = fm_ui_tab(&test_main_env.app);
	fm_select_none(tab);
	found = find_hit(&test_main_env.app, FM_HIT_ITEM, 2, &hit);
	check("g4f_item2_hit", found != 0);
	if (found != 0) {
		t += 50000ULL;
		batch[0] = make_touch_down(12, (float)(hit.x + 80), (float)(hit.y + 14), t);
		env_touch_round(&test_main_env, batch, 1U, t, 1);
		t += 50000ULL;
		batch[0] = make_touch_up(12, t);
		env_touch_round(&test_main_env, batch, 1U, t, 1);
		check("g4f_tap_after_cancel_works", tab->listing.entries[2].selected != 0);
	}

	/* 4g. Double tap just outside the gap (x=311 when width=300, inside mouse band [298,312)) must bypass fm_panes_event via main_touch_pointer. */
	test_main_env.app.panes.panes[0].chosen = 300;
	test_main_env.app.dirty = 1;
	(void)env_draw(&test_main_env, t + 10000ULL, t + 14000ULL);
	check("g4g_width_300", test_main_env.app.layout.sidebar.width == 300);
	t += 500000ULL;
	batch[0] = make_touch_down(13, 311.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 30000ULL;
	batch[0] = make_touch_up(13, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 120000ULL;
	batch[0] = make_touch_down(14, 311.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 30000ULL;
	batch[0] = make_touch_up(14, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	(void)env_draw(&test_main_env, t, t + 4000ULL);
	check("g4g_touch_pointer_keeps_300", test_main_env.app.layout.sidebar.width == 300);
	check("g4g_touch_pointer_reached_ui", test_main_env.app.pointer_x == 311);

	/* 4h. Touchpad scroll is swallowed while dragging a pane and passes through when idle. */
	tab = fm_ui_tab(&test_main_env.app);
	tab->scroll = 0;
	test_main_env.pointer_x = 500;
	test_main_env.pointer_y = 300;
	t += 500000ULL;
	batch[0] = make_touch_down(15, 305.0f, 300.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 16000ULL;
	batch[0] = make_touch_pad(60.0f, t);
	batch[1] = make_touch_pad_stop(t + 1000ULL);
	env_touch_round(&test_main_env, batch, 2U, t + 16000ULL, 1);
	check("g4h_pad_swallowed_during_drag", tab->scroll == 0);
	t += 32000ULL;
	batch[0] = make_touch_up(15, t);
	env_touch_round(&test_main_env, batch, 1U, t, 1);
	t += 50000ULL;
	batch[0] = make_touch_pad(60.0f, t);
	env_touch_round(&test_main_env, batch, 1U, t + 16000ULL, 1);
	check("g4h_pad_scrolls_when_idle", tab->scroll > 0);

	/* Cleans up group 4. */
	env_release(&test_ref_env);
	env_release(&test_main_env);
}

/* Group 5: verifies inline rename survives pane drag, and Quick Look/Info/Dialog block grabs and drop released drags cleanly. */
static void
test_group5_rename_and_overlays(
	struct kl_text *text,
	const char *root,
	const char *folder)
{
	struct fm_event ev;
	struct fm_tab *tab;
	char home[FM_PATH_MAX];
	char label[64];
	const char *usual;
	int overlay;
	int folders;
	size_t item;
	int width;
	int before;
	int error;

	/* Among the icons, the field shows the whole of a name wider than the cell. */
	snprintf(home, sizeof(home), "%s/home-g5", root);
	(void)setup_home(home);
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g5_env_init", error == 0);
	if (error != 0)
		return;
	test_main_env.app.view = FM_VIEW_ICONS;
	(void)env_draw(&test_main_env, 1000ULL, 2000ULL);
	fm_select_only(fm_ui_tab(&test_main_env.app), 1);
	fm_action_rename_begin(&test_main_env.app);
	(void)env_draw(&test_main_env, 2000ULL, 3000ULL);
	ev = make_text("untitled folder", 50ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 3000ULL, 3500ULL);
	(void)env_draw(&test_main_env, 3500ULL, 4000ULL);
	width = kl_text_width(text, test_main_env.app.rename.text, test_main_env.app.rename.length, 14U, 0);
	check("g5_icons_rename_shows_the_name", test_main_env.app.rename_shown != 0 && test_main_env.app.rename_rect.width >= width + 24);
	fm_action_rename_end(&test_main_env.app, 0);

	/* Sets up list view so rename draws inside the first row. */
	test_main_env.app.view = FM_VIEW_LIST;
	(void)env_draw(&test_main_env, 4000ULL, 5000ULL);

	/* 5a. Starts rename, types text, drags the sidebar gap, and confirms rename field and text stay intact. */
	tab = fm_ui_tab(&test_main_env.app);
	fm_select_only(tab, 0);
	fm_action_rename_begin(&test_main_env.app);
	(void)env_draw(&test_main_env, 10000ULL, 15000ULL);
	ev = make_text("draft-name", 100ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 100000ULL, 105000ULL);
	check("g5a_rename_started", test_main_env.app.focus == FM_FOCUS_RENAME && test_main_env.app.rename_shown != 0);
	check("g5a_rename_has_text", strcmp(test_main_env.app.rename.text, "draft-name.txt") == 0);

	/* Drags the gap from 212 to 292 while renaming. */
	ev = make_button(FM_BUTTON_LEFT, 1, 217, 200, 200ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_motion(297, 200, 220ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 220000ULL, 225000ULL);
	ev = make_button(FM_BUTTON_LEFT, 0, 297, 200, 240ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 240000ULL, 245000ULL);
	check("g5a_sidebar_resized_during_rename", test_main_env.app.layout.sidebar.width == 292);
	check("g5a_rename_still_active", test_main_env.app.focus == FM_FOCUS_RENAME && test_main_env.app.rename_shown != 0);
	check("g5a_rename_text_kept", strcmp(test_main_env.app.rename.text, "draft-name.txt") == 0);

	/* Closes rename before overlay tests. */
	fm_action_rename_end(&test_main_env.app, 0);
	test_main_env.app.panes.panes[0].chosen = 0;
	test_main_env.app.dirty = 1;
	(void)env_draw(&test_main_env, 300000ULL, 305000ULL);

	/* Get Info on every item tells of them together, and on one of it alone. */
	folders = 0;
	for (item = 0; item < tab->listing.count; item++) {
		tab->listing.entries[item].selected = 1;
		if (tab->listing.entries[item].folder != 0)
			folders++;
	}
	fm_info_open(&test_main_env.app);
	(void)env_draw(&test_main_env, 310000ULL, 315000ULL);
	check("get_info_counts_every_selected_item", tab->listing.count > 1U && test_main_env.app.info.several == (int)tab->listing.count);
	check("get_info_counts_the_folders", test_main_env.app.info.folders == folders);
	fm_info_close(&test_main_env.app);
	fm_select_only(tab, 0);
	fm_info_open(&test_main_env.app);
	check("get_info_of_one_item", test_main_env.app.info.several == 0);
	fm_info_close(&test_main_env.app);

	/* The usual folders right under the home folder have the sidebar's names; no other folder does. */
	usual = fm_places_usual("/home/u/Documents", "/home/u");
	check("usual_folder_of_the_home", usual != NULL && strcmp(usual, "Documents") == 0);
	check("usual_name_elsewhere", fm_places_usual("/home/u/Work/Documents", "/home/u") == NULL && fm_places_usual("/home/user/Documents", "/home/u") == NULL);
	check("usual_name_of_another_folder", fm_places_usual("/home/u/Today", "/home/u") == NULL);

	/* The sidebar's Desktop is the folder the user's directories' file names. */
	test_desktop_place(home);

	/* 5b. Tests Quick Look (0), Get Info (1), and Dialog (2). */
	for (overlay = 0; overlay < 3; overlay++) {
		/* Opens the overlay and verifies pressing and dragging the gap does nothing. */
		if (overlay == 0) {
			fm_select_only(tab, 0);
			fm_look_toggle(&test_main_env.app);
		} else if (overlay == 1) {
			fm_select_only(tab, 0);
			fm_info_open(&test_main_env.app);
		} else {
			test_main_env.app.dialog = FM_DIALOG_CLEAR_RECENTS;
		}
		before = test_main_env.app.layout.sidebar.width;
		ev = make_button(FM_BUTTON_LEFT, 1, before + 5, 200, 1000ULL + (uint64_t)overlay * 1000ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_motion(before + 85, 200, 1020ULL + (uint64_t)overlay * 1000ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_button(FM_BUTTON_LEFT, 0, before + 85, 200, 1040ULL + (uint64_t)overlay * 1000ULL);
		env_window_event(&test_main_env, &ev, 1);
		(void)env_draw(&test_main_env, 1040000ULL, 1045000ULL);
		snprintf(label, sizeof(label), "g5b_overlay%d_blocks_grab", overlay);
		check(label, test_main_env.app.layout.sidebar.width == before);

		/* Closes overlay, begins a drag, opens overlay while dragging, releases under overlay, closes, then moves mouse. */
		test_main_env.app.quicklook = 0;
		test_main_env.app.info_open = 0;
		test_main_env.app.dialog = FM_DIALOG_NONE;
		ev = make_button(FM_BUTTON_LEFT, 1, before + 5, 200, 1200ULL + (uint64_t)overlay * 1000ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_motion(before + 35, 200, 1220ULL + (uint64_t)overlay * 1000ULL);
		env_window_event(&test_main_env, &ev, 1);
		(void)env_draw(&test_main_env, 1220000ULL, 1225000ULL);
		before = test_main_env.app.layout.sidebar.width;
		if (overlay == 0) {
			fm_select_only(tab, 0);
			fm_look_toggle(&test_main_env.app);
		} else if (overlay == 1) {
			fm_select_only(tab, 0);
			fm_info_open(&test_main_env.app);
		} else {
			test_main_env.app.dialog = FM_DIALOG_CLEAR_RECENTS;
		}

		/* Releases while overlay is open: pn_let_go must end the drag. */
		ev = make_button(FM_BUTTON_LEFT, 0, before + 5, 200, 1240ULL + (uint64_t)overlay * 1000ULL);
		env_window_event(&test_main_env, &ev, 1);
		test_main_env.app.quicklook = 0;
		test_main_env.app.info_open = 0;
		test_main_env.app.dialog = FM_DIALOG_NONE;

		/* Motion after closing overlay must not drag the pane. */
		ev = make_motion(before + 95, 200, 1260ULL + (uint64_t)overlay * 1000ULL);
		env_window_event(&test_main_env, &ev, 1);
		(void)env_draw(&test_main_env, 1260000ULL, 1265000ULL);
		snprintf(label, sizeof(label), "g5b_overlay%d_no_stuck_drag", overlay);
		check(label, test_main_env.app.panes.dragging == 0 && test_main_env.app.layout.sidebar.width == before);
	}

	/* Also tests Escape cancels an active drag without changing width. */
	before = test_main_env.app.layout.sidebar.width;
	ev = make_button(FM_BUTTON_LEFT, 1, before + 5, 200, 5000ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_motion(before + 60, 200, 5020ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 5020000ULL, 5025000ULL);
	ev = make_key(KL_KEY_ESC, 1, 5030ULL);
	env_window_event(&test_main_env, &ev, 1);
	(void)env_draw(&test_main_env, 5030000ULL, 5035000ULL);
	check("g5c_escape_restores_width", test_main_env.app.panes.dragging == 0 && test_main_env.app.layout.sidebar.width == before);

	/* Cleans up group 5. */
	env_release(&test_main_env);
}

/* Group 6: verifies that a 200 ms whole frame switches the next drag into guide mode with 0 whole redraws until release. */
static void
test_group6_guide_mode(
	struct kl_text *text,
	const char *root,
	const char *folder)
{
	struct fm_event ev;
	char home[FM_PATH_MAX];
	int whole_draws;
	int partial_draws;
	int kind;
	int step;
	int error;

	/* Sets up a fresh 1120x720 window and feeds a 200 ms whole frame duration. */
	snprintf(home, sizeof(home), "%s/home-g6", root);
	(void)setup_home(home);
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g6_env_init", error == 0);
	if (error != 0)
		return;
	(void)env_draw(&test_main_env, 1000000ULL, 1200000ULL);
	check("g6_initial_212", test_main_env.app.layout.sidebar.width == 212);

	/* Grabs the gap and drags across 10 motion steps, counting whole vs partial redraws. */
	whole_draws = 0;
	partial_draws = 0;
	ev = make_button(FM_BUTTON_LEFT, 1, 217, 200, 2000ULL);
	env_window_event(&test_main_env, &ev, 1);
	kind = env_draw(&test_main_env, 2000000ULL, 2005000ULL);
	if (kind == 2)
		whole_draws++;
	else if (kind == 1)
		partial_draws++;
	for (step = 1; step <= 10; step++) {
		ev = make_motion(217 + step * 10, 200, 2000ULL + (uint64_t)step * 16ULL);
		env_window_event(&test_main_env, &ev, 1);
		kind = env_draw(&test_main_env, 2000000ULL + (uint64_t)step * 16000ULL, 2005000ULL + (uint64_t)step * 16000ULL);
		if (kind == 2)
			whole_draws++;
		else if (kind == 1)
			partial_draws++;
	}
	check("g6_guide_zero_whole_during_drag", whole_draws == 0);
	check("g6_guide_partial_draws_during_drag", partial_draws >= 10);
	check("g6_guide_layout_frozen_during_drag", test_main_env.app.layout.sidebar.width == 212);

	/* Releases the mouse: one whole frame applies the new 312 width. */
	ev = make_button(FM_BUTTON_LEFT, 0, 317, 200, 2300ULL);
	env_window_event(&test_main_env, &ev, 1);
	kind = env_draw(&test_main_env, 2300000ULL, 2500000ULL);
	check("g6_guide_release_draws_whole", kind == 2);
	check("g6_guide_release_width_312", test_main_env.app.layout.sidebar.width == 312);

	/* Cleans up group 6. */
	env_release(&test_main_env);
}

/* Group 7: verifies saving/loading files.pane.places, keeping files.column-width.*, and handling corrupt values. */
static void
test_group7_settings(
	struct kl_text *text,
	const char *root,
	const char *folder)
{
	const struct kl_settings_key *key;
	struct kl_settings *settings;
	struct fm_event ev;
	char home[FM_PATH_MAX];
	char conf[FM_PATH_MAX];
	char content[4096];
	int error;

	/* Verifies the key registration in settings-keys.c. */
	key = kl_settings_key_find("files.pane.places");
	check("g7_key_registered", key != NULL);
	if (key != NULL) {
		check("g7_key_props",
		      key->resolver == KL_SETTINGS_RESOLVER_APP &&
		      key->type == KL_SETTINGS_TYPE_INT &&
		      key->minimum == 0 &&
		      key->maximum == 2000 &&
		      key->fallback == 0);
	}

	/* Prepares a clean home and seeds files.column-width.kind before saving the pane width. */
	snprintf(home, sizeof(home), "%s/home-g7", root);
	(void)setup_home(home);
	snprintf(conf, sizeof(conf), "%s/.config/keiland/files.conf", home);
	settings = kl_settings_open(NULL, "files");
	check("g7_settings_open", settings != NULL);
	if (settings != NULL) {
		error = kl_settings_set_int(settings, "files.column-width.kind", 190, NULL);
		check("g7_seed_column_width", error == 0);
		kl_settings_close(settings);
	}

	/* Drags sidebar from 212 to 284 and saves via pn_keep_save. */
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g7_env1_init", error == 0);
	if (error != 0)
		return;
	(void)env_draw(&test_main_env, 1000ULL, 5000ULL);
	ev = make_button(FM_BUTTON_LEFT, 1, 217, 200, 1000ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_motion(289, 200, 1020ULL);
	env_window_event(&test_main_env, &ev, 1);
	ev = make_button(FM_BUTTON_LEFT, 0, 289, 200, 1040ULL);
	env_window_event(&test_main_env, &ev, 1);
	error = pn_keep_save(&test_main_env.app.panes, "files", 1040000ULL, 0);
	check("g7_save_284_ok", error == 0);
	env_release(&test_main_env);

	/* Verifies files.conf holds both pane.places=284 and the existing column-width.kind=190. */
	error = read_text_file(conf, content, sizeof(content));
	check("g7_conf_readable", error == 0);
	check("g7_conf_has_pane_284", strstr(content, "pane.places=284") != NULL);
	check("g7_conf_keeps_column_width", strstr(content, "column-width.kind=190") != NULL);

	/* Starts a fresh Files instance and verifies both sidebar width and column width reload. */
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g7_env2_init", error == 0);
	if (error == 0) {
		(void)env_draw(&test_main_env, 2000ULL, 6000ULL);
		check("g7_reload_sidebar_284", test_main_env.app.layout.sidebar.width == 284);
		check("g7_reload_column_190", test_main_env.app.column_widths[FM_COLUMN_KIND] == 190);

		/* Double clicks to reset sidebar width and saves: pane line leaves while column line stays. */
		ev = make_button(FM_BUTTON_LEFT, 1, 289, 200, 3000ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_button(FM_BUTTON_LEFT, 0, 289, 200, 3020ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_button(FM_BUTTON_LEFT, 1, 289, 200, 3120ULL);
		env_window_event(&test_main_env, &ev, 1);
		ev = make_button(FM_BUTTON_LEFT, 0, 289, 200, 3140ULL);
		env_window_event(&test_main_env, &ev, 1);
		error = pn_keep_save(&test_main_env.app.panes, "files", 3140000ULL, 1);
		check("g7_reset_save_ok", error == 0);
		env_release(&test_main_env);

		error = read_text_file(conf, content, sizeof(content));
		check("g7_reset_conf_readable", error == 0);
		check("g7_reset_removes_pane_line", strstr(content, "pane.places=") == NULL);
		check("g7_reset_keeps_column_line", strstr(content, "column-width.kind=190") != NULL);
	}

	/* Corrupt non-numeric value falls back to default 212 while keeping column widths. */
	(void)write_text_file(conf, "column-width.kind=190\npane.places=notanumber\n");
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g7_corrupt_text_init", error == 0);
	if (error == 0) {
		(void)env_draw(&test_main_env, 1000ULL, 5000ULL);
		check("g7_corrupt_text_default_212", test_main_env.app.layout.sidebar.width == 212);
		check("g7_corrupt_text_keeps_col", test_main_env.app.column_widths[FM_COLUMN_KIND] == 190);
		env_release(&test_main_env);
	}

	/* Negative value falls back to default 212. */
	(void)write_text_file(conf, "pane.places=-50\n");
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g7_corrupt_neg_init", error == 0);
	if (error == 0) {
		(void)env_draw(&test_main_env, 1000ULL, 5000ULL);
		check("g7_corrupt_neg_default_212", test_main_env.app.layout.sidebar.width == 212);
		env_release(&test_main_env);
	}

	/* Empty value falls back to default 212. */
	(void)write_text_file(conf, "garbage line\npane.places=\n");
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g7_corrupt_empty_init", error == 0);
	if (error == 0) {
		(void)env_draw(&test_main_env, 1000ULL, 5000ULL);
		check("g7_corrupt_empty_default_212", test_main_env.app.layout.sidebar.width == 212);
		env_release(&test_main_env);
	}

	/* Huge hand-edited value 99999 is clamped by settings-app to 2000 and by pn_layout to 360. */
	(void)write_text_file(conf, "pane.places=99999\n");
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g7_corrupt_over2000_init", error == 0);
	if (error == 0) {
		(void)env_draw(&test_main_env, 1000ULL, 5000ULL);
		check("g7_corrupt_over2000_clamps_360", test_main_env.app.layout.sidebar.width == 360);
		env_release(&test_main_env);
	}

	/* Value in 1..2000 below 180 clamps to minimum 180. */
	(void)write_text_file(conf, "pane.places=50\n");
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g7_low_value_init", error == 0);
	if (error == 0) {
		(void)env_draw(&test_main_env, 1000ULL, 5000ULL);
		check("g7_low_value_clamps_180", test_main_env.app.layout.sidebar.width == 180);
		env_release(&test_main_env);
	}

	/* Value inside 0..2000 above 360 clamps to maximum 360. */
	(void)write_text_file(conf, "pane.places=900\n");
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g7_high_value_init", error == 0);
	if (error == 0) {
		(void)env_draw(&test_main_env, 1000ULL, 5000ULL);
		check("g7_high_value_clamps_360", test_main_env.app.layout.sidebar.width == 360);
		env_release(&test_main_env);
	}
}

/*
 * A drop on the folder shown: nobody chose an operation, so the drop is left
 * to decide (FM_TASK_DROP); a copy the compositor chose stays a copy.  A
 * picture without file names is copied into the folder as a new file, and
 * nothing but a folder takes one.
 */
static void
test_group8_drop(
	struct kl_text *text,
	const char *root,
	const char *folder)
{
	const struct fm_hit *hit;
	struct fm_event ev;
	char home[FM_PATH_MAX];
	int differs;
	int trash;
	int index;
	int error;

	snprintf(home, sizeof(home), "%s/home-g8", root);
	(void)setup_home(home);
	error = env_init(&test_main_env, text, folder, TEST_WIDTH, TEST_HEIGHT);
	check("g8_env_init", error == 0);
	if (error != 0)
		return;
	(void)env_draw(&test_main_env, 1000ULL, 5000ULL);

	/* Dropped with no operation chosen. */
	ev = make_drop_enter(400, 200, 1000ULL);
	env_window_event(&test_main_env, &ev, 1);
	check("g8_folder_target", test_main_env.app.drag_target == FM_DRAG_FOLDER);
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_DROP;
	ev.time = 1010ULL;
	env_window_event(&test_main_env, &ev, 1);
	check("g8_drop_left_to_decide", test_main_env.app.request == FM_REQUEST_DROP && test_main_env.app.drop_operation == FM_TASK_DROP);

	/* Dropped with the compositor's copy. */
	ev = make_drop_enter(400, 200, 2000ULL);
	env_window_event(&test_main_env, &ev, 1);
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_DROP_ACTION;
	ev.action = FM_DND_COPY;
	ev.time = 2010ULL;
	env_window_event(&test_main_env, &ev, 1);
	ev.type = FM_EVENT_DROP;
	ev.time = 2020ULL;
	env_window_event(&test_main_env, &ev, 1);
	check("g8_drop_chosen_copy", test_main_env.app.drop_operation == FM_TASK_COPY);

	/* A picture without file names is a new file of the folder, and never asks, whatever was chosen last. */
	test_main_env.app.drop_action = FM_DND_ASK;
	test_main_env.app.drop_answer = 0;
	test_main_env.app.request = 0;
	ev = make_drop_enter(400, 200, 3000ULL);
	ev.focused = 0;
	ev.button = KL_DROP_IMAGE;
	env_window_event(&test_main_env, &ev, 1);
	differs = strcmp(test_main_env.app.drag_folder, folder);
	check("g8_picture_folder_target", test_main_env.app.drag_target == FM_DRAG_FOLDER && differs == 0);
	check("g8_picture_answered", test_main_env.app.drop_answer != 0 && fm_drop_accepts(&test_main_env.app) != 0);
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_DROP;
	ev.time = 3010ULL;
	env_window_event(&test_main_env, &ev, 1);
	check("g8_picture_dropped", test_main_env.app.request == FM_REQUEST_DROP && test_main_env.app.drop_content != 0);
	check("g8_picture_copied", test_main_env.app.drop_operation == FM_TASK_COPY && test_main_env.app.drop_asking == 0);

	/* Where it comes in over nothing that takes it, that is answered too. */
	test_main_env.app.drop_answer = 0;
	ev = make_drop_enter(2, TEST_HEIGHT - 2, 4000ULL);
	ev.focused = 0;
	ev.button = KL_DROP_IMAGE;
	env_window_event(&test_main_env, &ev, 1);
	check("g8_picture_no_target", test_main_env.app.drop_answer != 0 && fm_drop_accepts(&test_main_env.app) == 0);

	/* The Trash takes files alone. */
	trash = -1;
	for (index = 0; index < test_main_env.app.hit_count; index++) {
		hit = &test_main_env.app.hits[index];
		if (hit->kind == FM_HIT_PLACE && test_main_env.app.places.items[hit->index].location.kind == FM_LOCATION_TRASH)
			trash = index;
	}
	check("g8_trash_shown", trash >= 0);
	if (trash >= 0) {
		hit = &test_main_env.app.hits[trash];
		ev = make_drop_enter(hit->rect.x + hit->rect.width / 2, hit->rect.y + hit->rect.height / 2, 5000ULL);
		env_window_event(&test_main_env, &ev, 1);
		check("g8_trash_takes_files", test_main_env.app.drag_target == FM_DRAG_TRASH);
		ev.focused = 0;
		ev.button = KL_DROP_IMAGE;
		env_window_event(&test_main_env, &ev, 1);
		check("g8_trash_no_picture", fm_drop_accepts(&test_main_env.app) == 0);
	}

	/* Files after a picture are files again, and text alone is not taken. */
	ev = make_drop_enter(400, 200, 6000ULL);
	env_window_event(&test_main_env, &ev, 1);
	check("g8_files_again", test_main_env.app.drop_content == 0 && test_main_env.app.drag_target == FM_DRAG_FOLDER);
	ev.focused = 0;
	ev.button = KL_DROP_TEXT;
	env_window_event(&test_main_env, &ev, 1);
	check("g8_text_not_taken", fm_drop_accepts(&test_main_env.app) == 0);
	env_release(&test_main_env);
}

/*
 * The sidebar's Desktop with XDG_DESKTOP_DIR naming another folder of the
 * home: it leads there, and the list of favorites still holds <home>/Desktop
 * in its place.  The user's directories' file and the list are written back
 * to the default afterwards, for the checks that follow.
 */
static void
test_desktop_place(
	const char *home)
{
	static const char *const usual_names[] = { "Desktop", "Documents", "Downloads", "Pictures", "Music", "Movies" };
	static struct fm_places places;
	struct fm_place *place;
	char dirs_file[FM_PATH_MAX];
	char sidebar[FM_PATH_MAX];
	char desktop[FM_PATH_MAX];
	char work[FM_PATH_MAX];
	char other[FM_PATH_MAX];
	FILE *out;
	int index;
	int count;
	int found;
	int error;
	size_t name;

	/* The file names a folder of the home, which is there. */
	snprintf(dirs_file, sizeof(dirs_file), "%s/.config/user-dirs.dirs", home);
	snprintf(sidebar, sizeof(sidebar), "%s/.config/files/sidebar", home);
	snprintf(desktop, sizeof(desktop), "%s/Desktop", home);
	snprintf(work, sizeof(work), "%s/Work", home);
	snprintf(other, sizeof(other), "%s/Other", home);
	(void)mkdir(work, 0755);
	(void)mkdir(other, 0755);
	write_text(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/Work\"\n");

	/* One Desktop, with its name and icon, leading to that folder. */
	memset(&places, 0, sizeof(places));
	fm_places_init(&places, home);
	count = 0;
	found = -1;
	for (index = 0; index < places.count; index++) {
		if (strcmp(places.items[index].label, "Desktop") != 0)
			continue;
		count++;
		found = index;
	}
	check("desktop_place_one", count == 1);
	if (found < 0)
		goto restore;
	place = &places.items[found];
	check("desktop_place_icon", place->icon == KL_ICON_DESKTOP);
	check("desktop_place_path", strcmp(place->location.path, work) == 0);
	check("desktop_place_there", place->missing == 0);

	/* <home>/Desktop is the list's line for it, so it is there already. */
	error = fm_places_add_favorite(&places, desktop);
	check("desktop_place_not_added_twice", error == EEXIST);

	/* Another folder is added, and the list keeps <home>/Desktop for the Desktop. */
	error = fm_places_add_favorite(&places, other);
	check("desktop_place_other_added", error == 0);
	check("desktop_place_line_kept", sidebar_line(home, desktop) == 0);
	check("desktop_place_work_not_written", sidebar_line(home, work) < 0);

	/* The same after a read of the list, and after the Desktop is moved down and up. */
	fm_places_init(&places, home);
	check("desktop_place_read_back", strcmp(places.items[found].location.path, work) == 0);
	error = fm_places_move_favorite(&places, found, found + 1);
	check("desktop_place_moved_down", error == 0 && sidebar_line(home, desktop) == 1 && sidebar_line(home, work) < 0);
	fm_places_init(&places, home);
	check("desktop_place_moved_path", strcmp(places.items[found + 1].location.path, work) == 0);
	error = fm_places_move_favorite(&places, found + 1, found);
	check("desktop_place_moved_up", error == 0 && sidebar_line(home, desktop) == 0 && sidebar_line(home, work) < 0);

restore:
	/* The default again: the file's line, and the list of the usual folders. */
	write_text(dirs_file, "XDG_DESKTOP_DIR=\"$HOME/Desktop\"\n");
	out = fopen(sidebar, "w");
	if (out == NULL)
		return;
	for (name = 0U; name < sizeof(usual_names) / sizeof(usual_names[0]); name++)
		fprintf(out, "%s/%s\n", home, usual_names[name]);
	fclose(out);
}

/* Writes a file anew with a text. */
static void
write_text(
	const char *path,
	const char *text)
{
	FILE *out;

	/* A file that cannot be written is a failed check. */
	out = fopen(path, "w");
	if (out == NULL) {
		check("write_text", 0);
		return;
	}
	fputs(text, out);
	fclose(out);
}

/* The number of the line of the saved list that is a folder, from 0, or -1. */
static int
sidebar_line(
	const char *home,
	const char *folder)
{
	char path[FM_PATH_MAX];
	char line[FM_PATH_MAX];
	FILE *in;
	int number;
	int found;

	/* The list under the configuration directory. */
	snprintf(path, sizeof(path), "%s/.config/files/sidebar", home);
	in = fopen(path, "r");
	if (in == NULL)
		return -1;

	/* The first line that is the folder. */
	found = -1;
	for (number = 0; fgets(line, sizeof(line), in) != NULL; number++) {
		line[strcspn(line, "\n")] = '\0';
		if (found < 0 && strcmp(line, folder) == 0)
			found = number;
	}
	fclose(in);
	return found;
}
