/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Mail's resizable side panes (mailer/view.c, mailer/main.c,
 * mailer/store.c, panes/panes.c, panes/panes-keep.c, and libkeiland's UI,
 * drawing and app settings).
 *
 * Builds 30 deterministic messages including a heavily wrapped long body and
 * verifies:
 *   1. Untouched pixel SHA-256 identity at 1180, 1400, and 899 (list/reader),
 *      both opaque and glass, against the pre-change view.c digests.
 *   2. Dragging folders (220 -> 300) and messages (340 -> 440), shrinking to
 *      900 and restoring to 1180 (and 1200 on glass), checking card pixels
 *      match ml_view_panels and buttons/search stay inside their cards even
 *      at minimum widths.
 *   3. Vertical finger movement on the list border scrolls the message list,
 *      while horizontal movement steals and resizes.
 *   4. Reader scroll position ratio stays within 5% when body width changes
 *      mid-message, and widening near the end does not jump upward.
 *   5. Gaps cannot be grabbed when the account form hides the list divider,
 *      below 900 width, or while a modal question is shown.
 *   6. A modal question arriving mid-drag releases the drag so moving the
 *      pointer after answering does not resize the pane.
 *   7. Tab order is folders -> first gap -> message list -> second gap ->
 *      message reader buttons, and keyboard keys resize and reset.
 *   8. Dragging a gap while composing (Subject focused) keeps focus and text.
 *   9. Persistence through mailer.conf and drag report generation.
 *  10. Saving the accounts (mailer/account.c) keeps the pane widths and the
 *      other lines of mailer.conf, writes each account once, drops password
 *      lines, and leaves a file it cannot read as it is.
 *
 *     mailer-panes-host-test FONT FALLBACK HOME_DIR
 *
 * Prints a line for each failure; the last line is
 * "mailer-panes-host-test: PASS" or "mailer-panes-host-test: FAIL (N)".
 */

#include "userland/desktop/libkeiland/settings-private.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Avoids colliding with the test's main entry point when including mailer/main.c. */
#define main mailer_app_main
#include "userland/desktop/mailer/main.c"
#undef main

#include <errno.h>

/* The connection to the online accounts (mailer/offers.c) is not part of these tests: it never opens. */
int
ml_offers_open(
	struct kl_app *app,
	struct ml_offers_link **link)
{
	(void)app;
	*link = NULL;
	return EIO;
}

int
ml_offers_take(
	struct ml_offers_link *link,
	struct ml_offers *offers)
{
	(void)link;
	(void)offers;
	return 0;
}

void
ml_offers_close(
	struct ml_offers_link *link)
{
	(void)link;
}

/* Fixed starting timestamp (1000 s) used for deterministic frames. */
#define TEST_NOW_START		1000000000ULL

/* Widget ids from mailer/view.c verified during Tab order and focus checks. */
#define TEST_ID_NEW		1U
#define TEST_ID_GET		3U
#define TEST_ID_SEARCH		4U
#define TEST_ID_TOOL		7U
#define TEST_ID_SUBJECT		12U
#define TEST_ID_PANE		200U

/* The middle of Cancel of a new message in an 1180x740 window. */
#define TEST_CANCEL_X		1030.0
#define TEST_CANCEL_Y		32.0

/* The rows of the page of a new account in that window: the middle of the first, and from one to the next. */
#define TEST_ROW_X		700.0
#define TEST_ROW_Y		165.0
#define TEST_ROW_STEP		70.0

/* Evdev key codes for typing into the compose Subject field. */
#define TEST_KEY_H		35U
#define TEST_KEY_I		23U

/*
 * Wayland-free host kl_settings instance backed by settings-cache.c and
 * settings-app.c.
 */
struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
	uint32_t next_request;
};

/*
 * Running SHA-256 context (FIPS 180-4) used to verify raw frame pixels.
 */
struct test_sha256 {
	uint32_t state[8];
	uint64_t bits;
	uint8_t block[64];
	size_t used;
};

/* Total checks executed and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* Deterministic test clock and simulated frame cost in microseconds. */
static uint64_t test_now_us = TEST_NOW_START;
static uint64_t test_frame_cost_us = 5000ULL;

/* Simulated window geometry, glass mode, and scale returned by kl_window_* stubs. */
static uint32_t test_win_width = 1180U;
static uint32_t test_win_height = 740U;
static unsigned test_win_scale = KL_SCALE_BASE;
static int test_win_glass = 0;

/* The pointer shape last passed to kl_window_set_cursor, or TEST_NO_CURSOR before any. */
#define TEST_NO_CURSOR	99U
static unsigned test_cursor = TEST_NO_CURSOR;

/* Rounds of ml_loop left before the stub dispatch ends the loop. */
static unsigned test_rounds_left;

/* Last glass panels submitted by ml_draw via kl_window_set_glass. */
static struct kl_glass_panel test_glass_panels[ML_PANELS_MAX];
static size_t test_glass_count;

/* Counters for whole and partial presents observed via kl_window_present_parts. */
static unsigned test_present_whole;
static unsigned test_present_parts;

/* Fonts loaded once in main and shared across all test scenes. */
static struct kl_text test_font;

/* Pre-change pixel SHA-256 digests captured from unmodified mailer/view.c. */
static const char *const BASE_SHA_1180_OPAQUE = "9d32281362063b3bed40b73eade92dbddb81de44aa16e18c72a67928b47f935d";
static const char *const BASE_SHA_1180_GLASS = "16ef360a68ebddb53fb484b27f99e58a6afcd60bbb7d92096e5e54fda4ee276f";
static const char *const BASE_SHA_1400_OPAQUE = "c3140dd0e25893891d580407c4dc29838a122317d3c0fbd8d0b5a3cef3532231";
static const char *const BASE_SHA_1400_GLASS = "57e827dbe74c876815c9ef5cd9d8925c682d7b880903f9e8f060dbfb877dbd46";
static const char *const BASE_SHA_899_LIST_OPAQUE = "a2664747bd09e3793506a7d7f1175ed8142aec13efb1461f59b7c4c39a3b90b0";
static const char *const BASE_SHA_899_LIST_GLASS = "e4e62540225da75dada071717876234cf6c329c82afca0398961cf3863eb15bf";
static const char *const BASE_SHA_899_READER_OPAQUE = "4b59096329b361971a7f5f8ff504841d258c39449f907c6a98532ad9849d475a";
static const char *const BASE_SHA_899_READER_GLASS = "b7c15c565108f83edbb6d750a2560cd703a7120a202bb0e13dcae70bb02ad70c";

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

unsigned kl_appearance_get(const struct kl_appearance *appearance);

static void check(const char *name, int condition);
static uint32_t sha256_rotr(uint32_t value, unsigned bits);
static void sha256_transform(struct test_sha256 *ctx, const uint8_t block[64]);
static void sha256_init(struct test_sha256 *ctx);
static void sha256_update(struct test_sha256 *ctx, const uint8_t *data, size_t length);
static void sha256_final_hex(struct test_sha256 *ctx, char hex[65]);
static void hash_pixels(const uint32_t *pixels, size_t count, char hex[65]);
static void populate_store(void);
static int harness_init(struct ml_window *mailer, uint32_t width, uint32_t height, int glass);
static void harness_release(struct ml_window *mailer);
static void harness_resize(struct ml_window *mailer, uint32_t width, uint32_t height);
static void harness_draw(struct ml_window *mailer);
static void harness_tick_and_draw(struct ml_window *mailer);
static struct kl_window_event ev_motion(double x, double y);
static struct kl_window_event ev_button(uint32_t code, int pressed, double x, double y);
static struct kl_window_event ev_key(uint32_t code, int pressed, unsigned modifiers);
static struct kl_window_event ev_text_commit(const char *text);
static struct kl_window_event ev_text_preedit(const char *text);
static struct kl_window_event ev_touch_down(int32_t id, double x, double y);
static struct kl_window_event ev_touch_motion(int32_t id, double x, double y);
static struct kl_window_event ev_touch_up(int32_t id);
static void drag_mouse(struct ml_window *mailer, double x0, double y0, double x1, double y1);
static int verify_glass_cards_and_panels(struct ml_window *mailer, int expect_w0, int expect_w1, const char *label);
static int verify_controls_fit(struct ml_window *mailer, int w0, int w1, int glass, const char *label);
static void check_baseline_scene(const char *name, int width, int height, int glass, int opened, const char *expected_sha);
static void test_baseline_pixels(void);
static void test_drag_panels_and_bounds(void);
static void test_touch_vertical_scroll(void);
static void test_reader_scroll_preservation(void);
static void test_ungrabbable_states(void);
static void test_question_interrupts_drag(void);
static void test_tab_order_and_keys(void);
static void test_compose_focus_preserved(void);
static void test_compose_cancel_drawn(void);
static void test_services_choice_drawn(void);
static void test_persistence_and_report(void);
static void test_account_save_keeps_lines(const char *home);
static void test_form_servers(void);
static void run_round(struct ml_window *mailer);
static void test_pointer_shape(void);
static void write_text(const char *path, const char *text);
static size_t read_text(const char *path, char *text, size_t capacity);
static unsigned count_lines(const char *text, const char *start);

/*
 * Host appearance stub returning the default light appearance.
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	UNUSED_PARAMETER(appearance);

	/* Reports the light theme. */
	return KL_APPEARANCE_LIGHT;
}

/*
 * Returns the deterministic host test clock in microseconds.
 */
uint64_t
kl_clock_us(void)
{
	/* Reports the controlled test clock. */
	return test_now_us;
}

/*
 * Wayland-free host kl_settings_open backed by settings-app.c under HOME.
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

	/* Allocates the host settings record. */
	settings = calloc(1, sizeof(*settings));
	if (settings == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Initializes the cache and loads the application's conf file under HOME. */
	settings_cache_init(&settings->cache);
	settings->next_request = 1U;
	home = getenv("HOME");
	if (app != NULL && home != NULL && home[0] == '/') {
		error = settings_app_open(&settings->app, app, home);
		if (error == 0)
			settings_app_load(&settings->app, &settings->cache);
	}
	settings_cache_settle(&settings->cache);

	/* Succeeded: returns the open host settings handle. */
	return settings;
}

/*
 * Closes the host settings handle.
 */
void
kl_settings_close(
	struct kl_settings *settings)
{
	/* Frees the record. */
	free(settings);
}

/*
 * Copies a key's string value from the host settings cache.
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

	/* Verifies key existence and application file availability. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	if (found->resolver == KL_SETTINGS_RESOLVER_APP && !settings->app.used)
		return ENOTSUP;

	/* Reads the cached value. */
	error = settings_cache_get(&settings->cache, key, value, size, flags);
	if (error != 0)
		return error;

	/* Succeeded: value copied. */
	return 0;
}

/*
 * Reads an integer setting or returns fallback.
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

	/* Retrieves the string representation first. */
	error = kl_settings_get(settings, key, value, sizeof(value), NULL);
	if (error != 0)
		return fallback;

	/* Parses it according to the key table row. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return fallback;
	error = kl_settings_key_number(found, value, &number);
	if (error != 0)
		return fallback;

	/* Succeeded: returns the parsed integer. */
	return number;
}

/*
 * Writes an application setting into the host settings file and cache.
 */
int
kl_settings_set(
	struct kl_settings *settings,
	const char *key,
	const char *value,
	uint32_t *request)
{
	const struct kl_settings_key *found;
	uint32_t number;
	int error;

	/* Validates key existence, writability, and value bounds. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	if ((found->flags & KL_SETTINGS_KEY_READ_ONLY) != 0U)
		return EPERM;
	error = kl_settings_key_check(found, value);
	if (error != 0)
		return error;
	if (found->resolver != KL_SETTINGS_RESOLVER_APP || !settings->app.used)
		return ENOTSUP;

	/* Persists the key to disk and updates the in-memory cache. */
	error = settings_app_write(&settings->app, key, value);
	if (error != 0)
		return error;
	settings_cache_set(&settings->cache, key, value, 0U, 1U);
	number = settings->next_request;
	settings->next_request++;
	settings_cache_result(&settings->cache, number, 0);
	if (request != NULL)
		*request = number;

	/* Succeeded: setting saved. */
	return 0;
}

/*
 * Writes an integer application setting.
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

	/* Formats and writes the integer value. */
	(void)snprintf(text, sizeof(text), "%d", value);
	error = kl_settings_set(settings, key, text, request);
	if (error != 0)
		return error;

	/* Succeeded: integer setting saved. */
	return 0;
}

/*
 * Resets an application setting back to its default and removes its line.
 */
int
kl_settings_reset(
	struct kl_settings *settings,
	const char *key,
	uint32_t *request)
{
	const struct kl_settings_key *found;
	char fallback[16];
	uint32_t number;
	int error;

	/* Validates key existence and writability. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	if ((found->flags & KL_SETTINGS_KEY_READ_ONLY) != 0U)
		return EPERM;
	if (found->resolver != KL_SETTINGS_RESOLVER_APP || !settings->app.used)
		return ENOTSUP;

	/* Removes the line from the conf file and restores the default in cache. */
	error = settings_app_write(&settings->app, key, NULL);
	if (error != 0)
		return error;
	(void)snprintf(fallback, sizeof(fallback), "%d", found->fallback);
	settings_cache_set(&settings->cache, key, fallback, KL_SETTINGS_DEFAULT, 1U);
	number = settings->next_request;
	settings->next_request++;
	settings_cache_result(&settings->cache, number, 0);
	if (request != NULL)
		*request = number;

	/* Succeeded: setting reset. */
	return 0;
}

/*
 * Stubs for kl_settings_watch and kl_settings_dispatch needed to link main.c.
 */
int
kl_settings_watch(
	struct kl_settings *settings,
	const char *prefix,
	kl_settings_watch_fn fn,
	void *data,
	unsigned *watch)
{
	UNUSED_PARAMETER(settings);
	UNUSED_PARAMETER(prefix);
	UNUSED_PARAMETER(fn);
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(watch);

	/* Reports success without registering a compositor watch. */
	return 0;
}

/*
 * Dispatches no compositor events in the Wayland-free host test.
 */
int
kl_settings_dispatch(
	struct kl_settings *settings)
{
	UNUSED_PARAMETER(settings);

	/* Reports success with nothing to dispatch. */
	return 0;
}

/*
 * Stubs for kl_app_*, kl_window_*, kl_system_*, kl_file_chooser_*, and
 * mailer backend calls referenced by mailer/main.c.
 */
struct kl_app *
kl_app_open(
	const struct kl_app_options *options)
{
	UNUSED_PARAMETER(options);

	/* Not invoked in unit-driven window tests. */
	return NULL;
}

/*
 * Closes a stub application handle.
 */
void
kl_app_close(
	struct kl_app *app)
{
	UNUSED_PARAMETER(app);
}

/*
 * Stub window creation.
 */
struct kl_window *
kl_app_window_create(
	struct kl_app *app,
	const struct kl_window_options *options)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(options);

	/* Not invoked in unit-driven window tests. */
	return NULL;
}

/*
 * Stub display accessor.
 */
struct wl_display *
kl_app_display(
	const struct kl_app *app)
{
	UNUSED_PARAMETER(app);

	/* No Wayland display in host tests. */
	return NULL;
}

/*
 * Stub event dispatch.
 */
int
kl_app_dispatch(
	struct kl_app *app,
	int timeout_ms)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(timeout_ms);

	/* Ends the loop once the rounds the test asked for have run. */
	if (test_rounds_left == 0U)
		return 1;
	test_rounds_left--;

	/* Reports immediate completion. */
	return 0;
}

/*
 * Stub clipboard: the test has none.
 */
void
kl_window_copy(
	struct kl_window *window,
	const char *text,
	size_t length)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(text);
	UNUSED_PARAMETER(length);
}

/*
 * Stub window title: the test shows none.
 */
void
kl_window_set_title(
	struct kl_window *window,
	const char *title)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(title);
}

/*
 * Stub language: no desktop tells one, so Mail is in English.
 */
const char *
kl_app_language(
	const struct kl_app *app)
{
	UNUSED_PARAMETER(app);

	return "en";
}

/*
 * Stub cursor shape: remembers what the loop passed.
 */
int
kl_window_set_cursor(
	struct kl_window *window,
	unsigned cursor)
{
	UNUSED_PARAMETER(window);

	/* Records the shape for the checks. */
	test_cursor = cursor;

	/* Succeeded: the shape is taken. */
	return 0;
}

/*
 * Stub event queue take.
 */
int
kl_app_take(
	struct kl_app *app,
	struct kl_app_event *event)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(event);

	/* Reports no queued app events. */
	return 0;
}

/*
 * Stub thread post.
 */
int
kl_app_post(
	struct kl_app *app,
	uint32_t code,
	void *data)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(code);
	UNUSED_PARAMETER(data);

	/* Reports success. */
	return 0;
}

/*
 * Stub program launch.
 */
int
kl_launch(
	struct kl_app *app,
	const struct kl_launch_options *options)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(options);

	/* Reports success. */
	return 0;
}

/*
 * Stub desktop notification.
 */
int
kl_app_notify(
	struct kl_app *app,
	const char *title,
	const char *body)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(title);
	UNUSED_PARAMETER(body);

	/* Reports success. */
	return 0;
}

/*
 * Stub system interface accessor.
 */
struct kl_system *
kl_app_system(
	struct kl_app *app)
{
	UNUSED_PARAMETER(app);

	/* No compositor system handle in host tests. */
	return NULL;
}

/*
 * Stub scale opt-in.
 */
int
kl_window_follow_scale(
	struct kl_window *window)
{
	UNUSED_PARAMETER(window);

	/* Reports success. */
	return 0;
}

/*
 * Reports the simulated window scale.
 */
unsigned
kl_window_scale(
	const struct kl_window *window)
{
	UNUSED_PARAMETER(window);

	/* Reports the current test scale. */
	return test_win_scale;
}

/*
 * Stub frame pacing configuration.
 */
int
kl_window_set_pacing(
	struct kl_window *window,
	unsigned flags,
	unsigned max_fps)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(flags);
	UNUSED_PARAMETER(max_fps);

	/* Reports success. */
	return 0;
}

/*
 * Stub drop acceptance.
 */
int
kl_window_accept_drops(
	struct kl_window *window,
	unsigned types)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(types);

	/* Reports success. */
	return 0;
}

/*
 * Stub menu configuration.
 */
int
kl_window_set_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(entries);
	UNUSED_PARAMETER(count);

	/* Reports success. */
	return 0;
}

/*
 * Reports the simulated window dimensions to ml_resize.
 */
int
kl_window_present_resize(
	struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	UNUSED_PARAMETER(window);

	/* Supplies the simulated window size. */
	*width = test_win_width;
	*height = test_win_height;

	/* Succeeded: dimensions reported. */
	return 0;
}

/*
 * Reports whether the simulated window stands on compositor glass.
 */
int
kl_window_see_through(
	const struct kl_window *window)
{
	UNUSED_PARAMETER(window);

	/* Reports the simulated glass setting. */
	return test_win_glass;
}

/*
 * Reports that the simulated compositor is immediately ready for the next frame.
 */
int
kl_window_frame_wait(
	const struct kl_window *window,
	uint64_t now_us)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(now_us);

	/* Ready immediately. */
	return 0;
}

/*
 * Captures the glass panel descriptors submitted by ml_draw for verification.
 */
int
kl_window_set_glass(
	struct kl_window *window,
	const struct kl_glass_panel *panels,
	size_t count)
{
	size_t copy;

	UNUSED_PARAMETER(window);

	/* Copies the submitted panels into the test capture buffer. */
	copy = count;
	if (copy > ML_PANELS_MAX)
		copy = ML_PANELS_MAX;
	if (copy > 0U && panels != NULL)
		memcpy(test_glass_panels, panels, copy * sizeof(panels[0]));
	test_glass_count = copy;

	/* Succeeded: panels captured. */
	return 0;
}

/*
 * Records whole vs partial frame presents and advances the simulated frame clock.
 */
int
kl_window_present_parts(
	struct kl_window *window,
	const uint32_t *pixels,
	size_t stride,
	const struct kl_rect *parts,
	unsigned count)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(pixels);
	UNUSED_PARAMETER(stride);
	UNUSED_PARAMETER(parts);

	/* Counts whole vs partial presents and simulates render/present elapsed time. */
	if (count == 0U) {
		test_present_whole++;
	} else {
		test_present_parts++;
	}
	test_now_us += test_frame_cost_us;

	/* Succeeded: frame presented. */
	return 0;
}

/*
 * Stub toplevel accessor.
 */
struct xdg_toplevel *
kl_window_toplevel(
	const struct kl_window *window)
{
	UNUSED_PARAMETER(window);

	/* No Wayland toplevel in host tests. */
	return NULL;
}

/*
 * Stub drop answer.
 */
void
kl_window_answer_drop(
	struct kl_window *window,
	unsigned actions,
	unsigned preferred)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(actions);
	UNUSED_PARAMETER(preferred);
}

/*
 * Stub drop receiver.
 */
int
kl_window_receive_drop(
	struct kl_window *window,
	char **data,
	size_t *length,
	unsigned *type)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(type);

	/* No drop payload in host tests. */
	return ENOENT;
}

/*
 * Stub drop completion.
 */
void
kl_window_finish_drop(
	struct kl_window *window,
	unsigned action)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(action);
}

/*
 * Stub UI text-input bridge (no Wayland window).
 */
void
kl_ui_window_text(
	struct kl_ui *ui,
	struct kl_window *window)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(window);
}

/*
 * Stub file chooser open.
 */
struct kl_file_chooser *
kl_file_chooser_open(
	struct wl_display *display,
	struct xdg_toplevel *parent,
	const struct kl_file_chooser_options *options,
	const struct kl_file_chooser_listener *listener,
	void *data)
{
	UNUSED_PARAMETER(display);
	UNUSED_PARAMETER(parent);
	UNUSED_PARAMETER(options);
	UNUSED_PARAMETER(listener);
	UNUSED_PARAMETER(data);

	/* File chooser is unused in host tests. */
	return NULL;
}

/*
 * Stub file chooser destroy.
 */
void
kl_file_chooser_destroy(
	struct kl_file_chooser *chooser)
{
	UNUSED_PARAMETER(chooser);
}

/*
 * Stub file chooser count of files chosen.
 */
size_t
kl_file_chooser_count(
	const struct kl_file_chooser *chooser)
{
	UNUSED_PARAMETER(chooser);

	/* No chooser ever opens in host tests. */
	return 0;
}

/*
 * Stub file chooser path of a file chosen.
 */
const char *
kl_file_chooser_path(
	const struct kl_file_chooser *chooser,
	size_t index)
{
	UNUSED_PARAMETER(chooser);
	UNUSED_PARAMETER(index);

	/* No chooser ever opens in host tests. */
	return NULL;
}

/*
 * Stub sign-in code arrival report.
 */
int
kl_system_mail_arrived(
	struct kl_system *system,
	const struct kl_mail_arrival *arrival,
	uint32_t *request)
{
	UNUSED_PARAMETER(system);
	UNUSED_PARAMETER(arrival);
	UNUSED_PARAMETER(request);

	/* Reports success. */
	return 0;
}

/*
 * Stub system event dispatch.
 */
int
kl_system_dispatch(
	struct kl_system *system,
	unsigned *changed)
{
	UNUSED_PARAMETER(system);
	UNUSED_PARAMETER(changed);

	/* Reports success. */
	return 0;
}

/*
 * Stub sync thread start.
 */
int
ml_sync_start(
	const struct ml_account_config *accounts,
	size_t count,
	int (*ready)(void *context),
	void *context,
	struct ml_sync **made)
{
	UNUSED_PARAMETER(accounts);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(ready);
	UNUSED_PARAMETER(context);

	/* No background network thread in host tests. */
	*made = NULL;
	return 0;
}

/*
 * Stub sync thread stop.
 */
void
ml_sync_stop(
	struct ml_sync *sync)
{
	UNUSED_PARAMETER(sync);
}

/*
 * Stub sync queue.
 */
int
ml_sync_queue(
	struct ml_sync *sync,
	const struct ml_job *job)
{
	UNUSED_PARAMETER(sync);
	UNUSED_PARAMETER(job);

	/* Reports success. */
	return 0;
}

/*
 * Stub sync result take.
 */
int
ml_sync_take(
	struct ml_sync *sync,
	struct ml_result *result)
{
	UNUSED_PARAMETER(sync);
	UNUSED_PARAMETER(result);

	/* No pending network results. */
	return 0;
}

/*
 * Stub sync result release.
 */
void
ml_sync_release(
	struct ml_result *result)
{
	UNUSED_PARAMETER(result);
}

/*
 * Stub secret loader.
 */
int
ml_secret_load(
	const char *folder,
	const char *address,
	char *password,
	size_t size)
{
	UNUSED_PARAMETER(folder);
	UNUSED_PARAMETER(address);
	UNUSED_PARAMETER(password);
	UNUSED_PARAMETER(size);

	/* No password is kept for the tests' accounts. */
	return ENOENT;
}

/*
 * Stub secret saver.
 */
int
ml_secret_save(
	const char *folder,
	const char *address,
	const char *password)
{
	UNUSED_PARAMETER(folder);
	UNUSED_PARAMETER(address);
	UNUSED_PARAMETER(password);

	/* Reports success. */
	return 0;
}

/*
 * Stub tidy of the password files: the tests keep none.
 */
void
ml_secret_tidy(
	const char *folder)
{
	UNUSED_PARAMETER(folder);
}

/*
 * Stub message composer.
 */
int
ml_compose_with(
	const struct ml_account_config *account,
	const char *to,
	const char *cc,
	const char *subject,
	const char *body,
	const char *reply_to_id,
	const struct ml_attachment *attachments,
	size_t count,
	time_t now,
	char **raw,
	size_t *length)
{
	UNUSED_PARAMETER(account);
	UNUSED_PARAMETER(to);
	UNUSED_PARAMETER(cc);
	UNUSED_PARAMETER(subject);
	UNUSED_PARAMETER(body);
	UNUSED_PARAMETER(reply_to_id);
	UNUSED_PARAMETER(attachments);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(now);
	UNUSED_PARAMETER(raw);
	UNUSED_PARAMETER(length);

	/* Not invoked in UI pane tests. */
	return ENOTSUP;
}

/*
 * Stub server address parser.
 */
int
ml_server_parse(
	const char *text,
	unsigned fallback_port,
	struct ml_server *server)
{
	const char *colon;

	/* The host and the port, as conn.c (which needs the network) reads them. */
	memset(server, 0, sizeof(*server));
	(void)snprintf(server->host, sizeof(server->host), "%s", text);
	server->host[strcspn(server->host, ":")] = '\0';
	server->port = fallback_port;
	colon = strchr(text, ':');
	if (colon != NULL)
		server->port = (unsigned)strtoul(colon + 1, NULL, 10);
	if (server->port == 993U || server->port == 465U)
		server->secure = 1;
	return 0;
}

/* A test that takes this file for its window and stubs has a main of its own. */
#ifndef MAILER_PANES_NO_MAIN

/*
 * Runs all host tests for Mail's resizable side panes.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* Expects the main font, fallback font, and isolated HOME directory. */
	if (argc != 4) {
		fprintf(stderr, "usage: mailer-panes-host-test FONT FALLBACK HOME_DIR\n");
		return 2;
	}

	/* Keeps all settings reads and writes inside the test directory. */
	error = setenv("HOME", argv[3], 1);
	if (error != 0) {
		fprintf(stderr, "setenv HOME failed\n");
		return 2;
	}

	/* Opens the desktop fonts shared by all scenes. */
	error = kl_text_open(&test_font, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "kl_text_open failed: %d\n", error);
		return 2;
	}

	/* Executes each verification suite in turn. */
	test_baseline_pixels();
	test_drag_panels_and_bounds();
	test_touch_vertical_scroll();
	test_reader_scroll_preservation();
	test_ungrabbable_states();
	test_question_interrupts_drag();
	test_tab_order_and_keys();
	test_compose_focus_preserved();
	test_compose_cancel_drawn();
	test_services_choice_drawn();
	test_persistence_and_report();
	test_pointer_shape();
	test_account_save_keeps_lines(argv[3]);
	test_form_servers();

	/* Releases shared resources. */
	kl_text_close(&test_font);
	ml_store_release();

	/* Reports overall pass or failure count on the final line. */
	if (test_failures != 0U) {
		printf("mailer-panes-host-test: FAIL (%u of %u)\n", test_failures, test_checks);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("mailer-panes-host-test: PASS\n");
	return 0;
}

#endif

/* Records one test assertion result and prints diagnostics on failure. */
static void
check(
	const char *name,
	int condition)
{
	/* Counts every check executed. */
	test_checks++;

	/* Prints the failing check name and increments failure count. */
	if (!condition) {
		printf("FAIL: %s\n", name);
		test_failures++;
	}
}

/* Rotates a 32-bit word right by bits. */
static uint32_t
sha256_rotr(
	uint32_t value,
	unsigned bits)
{
	/* Standard 32-bit right rotation. */
	return (value >> bits) | (value << (32U - bits));
}

/* Compresses one 64-byte SHA-256 block into ctx->state. */
static void
sha256_transform(
	struct test_sha256 *ctx,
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
	uint32_t temp1;
	uint32_t temp2;
	unsigned i;

	/* Expands the 16 big-endian words into the 64-word schedule. */
	for (i = 0U; i < 16U; i++) {
		w[i] = ((uint32_t)block[i * 4U] << 24) |
		       ((uint32_t)block[i * 4U + 1U] << 16) |
		       ((uint32_t)block[i * 4U + 2U] << 8) |
		       (uint32_t)block[i * 4U + 3U];
	}
	for (i = 16U; i < 64U; i++) {
		s0 = sha256_rotr(w[i - 15U], 7U) ^ sha256_rotr(w[i - 15U], 18U) ^ (w[i - 15U] >> 3);
		s1 = sha256_rotr(w[i - 2U], 17U) ^ sha256_rotr(w[i - 2U], 19U) ^ (w[i - 2U] >> 10);
		w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
	}

	/* Initializes working variables from current hash state. */
	a = ctx->state[0];
	b = ctx->state[1];
	c = ctx->state[2];
	d = ctx->state[3];
	e = ctx->state[4];
	f = ctx->state[5];
	g = ctx->state[6];
	h = ctx->state[7];

	/* Runs the 64 SHA-256 compression rounds. */
	for (i = 0U; i < 64U; i++) {
		s1 = sha256_rotr(e, 6U) ^ sha256_rotr(e, 11U) ^ sha256_rotr(e, 25U);
		ch = (e & f) ^ ((~e) & g);
		temp1 = h + s1 + ch + sha256_k[i] + w[i];
		s0 = sha256_rotr(a, 2U) ^ sha256_rotr(a, 13U) ^ sha256_rotr(a, 22U);
		maj = (a & b) ^ (a & c) ^ (b & c);
		temp2 = s0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + temp1;
		d = c;
		c = b;
		b = a;
		a = temp1 + temp2;
	}

	/* Adds compressed chunk back into the running state. */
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
	struct test_sha256 *ctx)
{
	/* Sets initial hash constants and clears counters. */
	ctx->state[0] = 0x6a09e667U;
	ctx->state[1] = 0xbb67ae85U;
	ctx->state[2] = 0x3c6ef372U;
	ctx->state[3] = 0xa54ff53aU;
	ctx->state[4] = 0x510e527fU;
	ctx->state[5] = 0x9b05688cU;
	ctx->state[6] = 0x1f83d9abU;
	ctx->state[7] = 0x5be0cd19U;
	ctx->bits = 0ULL;
	ctx->used = 0U;
}

/* Feeds bytes into the SHA-256 context. */
static void
sha256_update(
	struct test_sha256 *ctx,
	const uint8_t *data,
	size_t length)
{
	size_t index;

	/* Buffers input bytes and compresses each full 64-byte block. */
	for (index = 0U; index < length; index++) {
		ctx->block[ctx->used] = data[index];
		ctx->used++;
		ctx->bits += 8ULL;
		if (ctx->used == 64U) {
			sha256_transform(ctx, ctx->block);
			ctx->used = 0U;
		}
	}
}

/* Finalizes the SHA-256 digest and formats it as 64 lowercase hex digits. */
static void
sha256_final_hex(
	struct test_sha256 *ctx,
	char hex[65])
{
	uint64_t total_bits;
	unsigned i;

	/* Appends the 0x80 padding bit and zero-pads to 56 mod 64 bytes. */
	total_bits = ctx->bits;
	ctx->block[ctx->used] = 0x80U;
	ctx->used++;
	if (ctx->used > 56U) {
		while (ctx->used < 64U) {
			ctx->block[ctx->used] = 0U;
			ctx->used++;
		}
		sha256_transform(ctx, ctx->block);
		ctx->used = 0U;
	}
	while (ctx->used < 56U) {
		ctx->block[ctx->used] = 0U;
		ctx->used++;
	}

	/* Appends the 64-bit big-endian bit length and compresses the final block. */
	for (i = 0U; i < 8U; i++)
		ctx->block[56U + i] = (uint8_t)(total_bits >> ((7U - i) * 8U));
	sha256_transform(ctx, ctx->block);

	/* Formats the 8 state words as 64 lowercase hexadecimal characters. */
	for (i = 0U; i < 8U; i++)
		(void)snprintf(hex + i * 8U, 9U, "%08x", ctx->state[i]);
	hex[64] = '\0';
}

/* Computes the lowercase SHA-256 hex digest of a raw pixel buffer. */
static void
hash_pixels(
	const uint32_t *pixels,
	size_t count,
	char hex[65])
{
	struct test_sha256 ctx;

	/* Hashes the raw bytes of the 32-bit pixel array. */
	sha256_init(&ctx);
	sha256_update(&ctx, (const uint8_t *)pixels, count * sizeof(pixels[0]));
	sha256_final_hex(&ctx, hex);
}

/* Populates the mail store with 2 accounts and 30 deterministic inbox messages. */
static void
populate_store(void)
{
	struct ml_account_config acct;
	struct ml_message msg;
	char long_body[8192];
	char from_name[64];
	char from_addr[64];
	char subject[96];
	char date_short[32];
	char date_long[64];
	char body[160];
	char msg_id[64];
	size_t off;
	int n;
	int i;

	/* Resets the store before seeding deterministic accounts and messages. */
	ml_store_release();

	/* Adds the Personal account. */
	memset(&acct, 0, sizeof(acct));
	(void)snprintf(acct.name, sizeof(acct.name), "Personal");
	(void)snprintf(acct.address, sizeof(acct.address), "alex@example.net");
	(void)snprintf(acct.user, sizeof(acct.user), "alex@example.net");
	(void)snprintf(acct.imap.host, sizeof(acct.imap.host), "imap.example.net");
	acct.imap.port = 993U;
	acct.imap.secure = 1;
	(void)snprintf(acct.smtp.host, sizeof(acct.smtp.host), "smtp.example.net");
	acct.smtp.port = 465U;
	acct.smtp.secure = 1;
	(void)ml_store_add_account(&acct);

	/* Adds the Work account. */
	memset(&acct, 0, sizeof(acct));
	(void)snprintf(acct.name, sizeof(acct.name), "Work");
	(void)snprintf(acct.address, sizeof(acct.address), "alex@corp.example");
	(void)snprintf(acct.user, sizeof(acct.user), "alex@corp.example");
	(void)snprintf(acct.imap.host, sizeof(acct.imap.host), "imap.corp.example");
	acct.imap.port = 993U;
	acct.imap.secure = 1;
	(void)snprintf(acct.smtp.host, sizeof(acct.smtp.host), "smtp.corp.example");
	acct.smtp.port = 465U;
	acct.smtp.secure = 1;
	(void)ml_store_add_account(&acct);

	/* Builds a 24-paragraph body that wraps heavily across width changes. */
	off = 0U;
	long_body[0] = '\0';
	for (i = 1; i <= 24; i++) {
		n = snprintf(long_body + off, sizeof(long_body) - off,
			     "Paragraph %02d explains how the desktop mail client wraps longer sentences across several lines when the reading pane narrows or widens during interactive resizing of the split columns, keeping the reading position steady for the user.\n\n",
			     i);
		if (n > 0 && off + (size_t)n < sizeof(long_body))
			off += (size_t)n;
	}

	/* Inserts message 0 (newest, selected initially, with long body, attachment, and code). */
	memset(&msg, 0, sizeof(msg));
	msg.account = 0;
	msg.folder = ML_INBOX;
	msg.flags = ML_UNREAD | ML_ATTACHMENT;
	msg.uid = 100U;
	msg.date = (time_t)1791200000L;
	msg.from_name = "Alice Martin";
	msg.from_address = "alice@example.net";
	msg.color = KL_RGB(0x2d9cdb);
	msg.to = "alex@example.net";
	msg.cc = "";
	msg.subject = "Quarterly notes and long layout report";
	msg.date_short = "09:41";
	msg.date_long = "Monday, 5 October 2026 at 09:41";
	msg.body = long_body;
	msg.file_name = "notes.pdf";
	msg.file_detail = "File, 128 KB";
	msg.code = "482913";
	msg.message_id = "<msg-00@example.net>";
	(void)ml_store_insert(&msg);

	/* Inserts 29 additional inbox messages so the list scrolls over many rows. */
	for (i = 1; i < 30; i++) {
		(void)snprintf(from_name, sizeof(from_name), "Sender %02d", i);
		(void)snprintf(from_addr, sizeof(from_addr), "sender%02d@example.net", i);
		(void)snprintf(subject, sizeof(subject), "Inbox message number %02d", i);
		(void)snprintf(date_short, sizeof(date_short), "09:%02d", i);
		(void)snprintf(date_long, sizeof(date_long), "Monday, 5 October 2026 at 09:%02d", i);
		(void)snprintf(body, sizeof(body), "Message %02d body line for the mail list preview and reading pane.", i);
		(void)snprintf(msg_id, sizeof(msg_id), "<msg-%02d@example.net>", i);

		memset(&msg, 0, sizeof(msg));
		msg.account = 0;
		msg.folder = ML_INBOX;
		msg.flags = ((i % 2) == 1) ? ML_UNREAD : 0U;
		msg.uid = (uint32_t)(100 + i);
		msg.date = (time_t)(1791200000L - (long)i * 3600L);
		msg.from_name = from_name;
		msg.from_address = from_addr;
		msg.color = KL_RGB(0x2f7cf6);
		msg.to = "alex@example.net";
		msg.cc = "";
		msg.subject = subject;
		msg.date_short = date_short;
		msg.date_long = date_long;
		msg.body = body;
		msg.message_id = msg_id;
		(void)ml_store_insert(&msg);
	}
}

/* Initializes a simulated ml_window backed by the real view and main.c handlers. */
static int
harness_init(
	struct ml_window *mailer,
	uint32_t width,
	uint32_t height,
	int glass)
{
	int error;

	/* Seeds the store and clears window state and frame counters. */
	populate_store();
	memset(mailer, 0, sizeof(*mailer));
	test_now_us = TEST_NOW_START;
	test_frame_cost_us = 5000ULL;
	test_win_width = width;
	test_win_height = height;
	test_win_scale = KL_SCALE_BASE;
	test_win_glass = glass;
	test_glass_count = 0U;
	test_present_whole = 0U;
	test_present_parts = 0U;

	/* Initializes the view and UI contexts. */
	error = ml_view_init(&mailer->view);
	if (error != 0)
		return -1;
	mailer->ui = kl_ui_create();
	if (mailer->ui == NULL) {
		ml_view_release(&mailer->view);
		return -1;
	}
	mailer->dialog_ui = kl_ui_create();
	if (mailer->dialog_ui == NULL) {
		kl_ui_destroy(mailer->ui);
		ml_view_release(&mailer->view);
		return -1;
	}

	/* Sets scale, fonts, theme, and allocates the first canvas through ml_resize. */
	mailer->scale = KL_SCALE_BASE;
	kl_ui_set_scale(mailer->ui, mailer->scale);
	kl_ui_set_scale(mailer->dialog_ui, mailer->scale);
	mailer->style.text = &test_font;
	mailer->style.theme = kl_theme_default();
	error = ml_resize(mailer);
	if (error != 0) {
		kl_ui_destroy(mailer->dialog_ui);
		kl_ui_destroy(mailer->ui);
		ml_view_release(&mailer->view);
		return -1;
	}

	/* Succeeded: simulated window is ready for input and drawing. */
	return 0;
}

/* Releases all allocations owned by a simulated ml_window. */
static void
harness_release(
	struct ml_window *mailer)
{
	/* Frees UI handles, canvas, pixel buffer, and view state. */
	kl_ui_destroy(mailer->dialog_ui);
	kl_ui_destroy(mailer->ui);
	if (mailer->canvas_made)
		kl_canvas_release(&mailer->canvas);
	free(mailer->pixels);
	ml_view_release(&mailer->view);
	memset(mailer, 0, sizeof(*mailer));
}

/* Resizes the simulated window and marks it dirty through ml_resize. */
static void
harness_resize(
	struct ml_window *mailer,
	uint32_t width,
	uint32_t height)
{
	/* Updates simulated window size and invokes the real ml_resize path. */
	test_win_width = width;
	test_win_height = height;
	(void)ml_resize(mailer);
}

/* Advances the clock slightly and draws one frame through main.c's ml_draw. */
static void
harness_draw(
	struct ml_window *mailer)
{
	/* Advances deterministic time and executes ml_draw. */
	test_now_us += 16000ULL;
	ml_draw(mailer, test_now_us);
}

/* Advances pane timers via pn_tick and draws a frame through ml_draw. */
static void
harness_tick_and_draw(
	struct ml_window *mailer)
{
	unsigned pane_flags;

	/* Advances time, runs pn_tick just as ml_loop does, and draws. */
	test_now_us += 16000ULL;
	pane_flags = pn_tick(&mailer->view.panes, mailer->ui, test_now_us);
	if ((pane_flags & PN_WHOLE) != 0U)
		mailer->dirty = 1;
	if ((pane_flags & PN_PART) != 0U)
		mailer->lit_changed = 1;
	ml_draw(mailer, test_now_us);
}

/* Constructs a pointer motion window event at (x, y). */
static struct kl_window_event
ev_motion(
	double x,
	double y)
{
	struct kl_window_event ev;

	/* Fills motion coordinates and timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_MOTION;
	ev.x = x;
	ev.y = y;
	ev.time_us = test_now_us;
	ev.arrival_us = test_now_us;

	/* Reports the constructed event. */
	return ev;
}

/* Constructs a pointer button window event. */
static struct kl_window_event
ev_button(
	uint32_t code,
	int pressed,
	double x,
	double y)
{
	struct kl_window_event ev;

	/* Fills button code, state, coordinates, and timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_BUTTON;
	ev.code = code;
	ev.pressed = pressed;
	ev.x = x;
	ev.y = y;
	ev.time_us = test_now_us;
	ev.arrival_us = test_now_us;

	/* Reports the constructed event. */
	return ev;
}

/* Constructs a keyboard key window event. */
static struct kl_window_event
ev_key(
	uint32_t code,
	int pressed,
	unsigned modifiers)
{
	struct kl_window_event ev;

	/* Fills key code, press state, modifiers, and timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_KEY;
	ev.code = code;
	ev.pressed = pressed;
	ev.modifiers = modifiers;
	ev.time_us = test_now_us;
	ev.arrival_us = test_now_us;

	/* Reports the constructed event. */
	return ev;
}

/* Constructs an input-method text commit event. */
static struct kl_window_event
ev_text_commit(
	const char *text)
{
	struct kl_window_event ev;

	/* Fills committed UTF-8 text and timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TEXT_COMMIT;
	(void)snprintf(ev.text, sizeof(ev.text), "%s", text);
	ev.time_us = test_now_us;
	ev.arrival_us = test_now_us;

	/* Reports the constructed event. */
	return ev;
}

/* Constructs an input-method preedit event. */
static struct kl_window_event
ev_text_preedit(
	const char *text)
{
	struct kl_window_event ev;

	/* Fills preedit text with cursor at its end. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TEXT_PREEDIT;
	(void)snprintf(ev.text, sizeof(ev.text), "%s", text);
	ev.begin = (int32_t)strlen(ev.text);
	ev.end = ev.begin;
	ev.time_us = test_now_us;
	ev.arrival_us = test_now_us;

	/* Reports the constructed event. */
	return ev;
}

/* Constructs a touch-down window event. */
static struct kl_window_event
ev_touch_down(
	int32_t id,
	double x,
	double y)
{
	struct kl_window_event ev;

	/* Fills touch id, coordinates, and timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TOUCH_DOWN;
	ev.id = id;
	ev.x = x;
	ev.y = y;
	ev.time_us = test_now_us;
	ev.arrival_us = test_now_us;

	/* Reports the constructed event. */
	return ev;
}

/* Constructs a touch-motion window event. */
static struct kl_window_event
ev_touch_motion(
	int32_t id,
	double x,
	double y)
{
	struct kl_window_event ev;

	/* Fills touch id, coordinates, and timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TOUCH_MOTION;
	ev.id = id;
	ev.x = x;
	ev.y = y;
	ev.time_us = test_now_us;
	ev.arrival_us = test_now_us;

	/* Reports the constructed event. */
	return ev;
}

/* Constructs a touch-up window event. */
static struct kl_window_event
ev_touch_up(
	int32_t id)
{
	struct kl_window_event ev;

	/* Fills touch id and timestamp. */
	memset(&ev, 0, sizeof(ev));
	ev.kind = KL_WINDOW_TOUCH_UP;
	ev.id = id;
	ev.time_us = test_now_us;
	ev.arrival_us = test_now_us;

	/* Reports the constructed event. */
	return ev;
}

/* Performs a mouse drag from (x0, y0) to (x1, y1) through real ml_input and ml_draw. */
static void
drag_mouse(
	struct ml_window *mailer,
	double x0,
	double y0,
	double x1,
	double y1)
{
	struct kl_window_event ev;
	double mid_x;

	/* Moves over the gap, presses left button, drags across, and releases. */
	test_now_us += 500000ULL;
	ev = ev_motion(x0, y0);
	ml_input(mailer, &ev);
	harness_draw(mailer);

	ev = ev_button(KL_BUTTON_LEFT, 1, x0, y0);
	ml_input(mailer, &ev);
	harness_draw(mailer);

	mid_x = (x0 + x1) * 0.5;
	ev = ev_motion(mid_x, y1);
	ml_input(mailer, &ev);
	harness_draw(mailer);

	ev = ev_motion(x1, y1);
	ml_input(mailer, &ev);
	harness_draw(mailer);

	ev = ev_button(KL_BUTTON_LEFT, 0, x1, y1);
	ml_input(mailer, &ev);
	harness_draw(mailer);

	/* Moves pointer away so no hover bar lingers on subsequent gap pixel checks. */
	ev = ev_motion(10.0, 10.0);
	ml_input(mailer, &ev);
	harness_draw(mailer);
}

/* Checks that glass card pixels and ml_view_panels rectangles match expected widths. */
static int
verify_glass_cards_and_panels(
	struct ml_window *mailer,
	int expect_w0,
	int expect_w1,
	const char *label)
{
	struct kl_glass_panel panels[ML_PANELS_MAX];
	char name[160];
	size_t count;
	int gap;
	int width;
	int height;
	int expect_x1;
	int expect_x2;
	int expect_w2;
	int gap_clean;
	int edges_ok;
	int x;
	int y;
	uint32_t px;

	/* Computes the expected three glass card positions. */
	gap = 10;
	width = (int)mailer->logical_width;
	height = (int)mailer->logical_height;
	expect_x1 = expect_w0 + gap;
	expect_x2 = expect_x1 + expect_w1 + gap;
	expect_w2 = width - expect_x2;

	/* Queries ml_view_panels directly and compares with expected rectangles and ml_draw's capture. */
	count = ml_view_panels(&mailer->view, width, height, panels, ML_PANELS_MAX);
	(void)snprintf(name, sizeof(name), "%s: panel count is 3", label);
	check(name, count == 3U && test_glass_count == 3U);
	if (count != 3U)
		return 0;

	(void)snprintf(name, sizeof(name), "%s: panel 0 matches sidebar card", label);
	check(name,
	      panels[0].x == 0 &&
	      panels[0].y == 0 &&
	      panels[0].width == expect_w0 &&
	      panels[0].height == height &&
	      panels[0].radius == 16 &&
	      test_glass_panels[0].x == panels[0].x &&
	      test_glass_panels[0].width == panels[0].width);

	(void)snprintf(name, sizeof(name), "%s: panel 1 matches list card", label);
	check(name,
	      panels[1].x == expect_x1 &&
	      panels[1].y == 0 &&
	      panels[1].width == expect_w1 &&
	      panels[1].height == height &&
	      panels[1].radius == 16 &&
	      test_glass_panels[1].x == panels[1].x &&
	      test_glass_panels[1].width == panels[1].width);

	(void)snprintf(name, sizeof(name), "%s: panel 2 matches reader card", label);
	check(name,
	      panels[2].x == expect_x2 &&
	      panels[2].y == 0 &&
	      panels[2].width == expect_w2 &&
	      panels[2].height == height &&
	      panels[2].radius == 16 &&
	      test_glass_panels[2].x == panels[2].x &&
	      test_glass_panels[2].width == panels[2].width);

	/* Verifies every pixel in both glass gaps is completely clear (alpha 0, no overflow). */
	gap_clean = 1;
	for (y = 0; y < height && gap_clean; y++) {
		for (x = expect_w0; x < expect_x1; x++) {
			px = mailer->pixels[(size_t)y * (size_t)mailer->width + (size_t)x];
			if (px != 0U) {
				gap_clean = 0;
				break;
			}
		}
		for (x = expect_x1 + expect_w1; x < expect_x2 && gap_clean; x++) {
			px = mailer->pixels[(size_t)y * (size_t)mailer->width + (size_t)x];
			if (px != 0U) {
				gap_clean = 0;
				break;
			}
		}
	}
	(void)snprintf(name, sizeof(name), "%s: glass gaps have no stray or overflowing pixels", label);
	check(name, gap_clean);

	/* Verifies rendered card interiors just inside each edge have nonzero alpha along mid-height. */
	y = height / 2;
	edges_ok = 1;
	if ((mailer->pixels[(size_t)y * (size_t)mailer->width + 2U] >> 24) == 0U)
		edges_ok = 0;
	if ((mailer->pixels[(size_t)y * (size_t)mailer->width + (size_t)(expect_w0 - 2)] >> 24) == 0U)
		edges_ok = 0;
	if ((mailer->pixels[(size_t)y * (size_t)mailer->width + (size_t)(expect_x1 + 2)] >> 24) == 0U)
		edges_ok = 0;
	if ((mailer->pixels[(size_t)y * (size_t)mailer->width + (size_t)(expect_x1 + expect_w1 - 2)] >> 24) == 0U)
		edges_ok = 0;
	if ((mailer->pixels[(size_t)y * (size_t)mailer->width + (size_t)(expect_x2 + 2)] >> 24) == 0U)
		edges_ok = 0;
	if ((mailer->pixels[(size_t)y * (size_t)mailer->width + (size_t)(width - 2)] >> 24) == 0U)
		edges_ok = 0;
	(void)snprintf(name, sizeof(name), "%s: rendered card edges align with panel bounds", label);
	check(name, edges_ok);

	/* Succeeded: card and panel checks finished. */
	return gap_clean && edges_ok;
}

/* Verifies that sidebar buttons, list search field, and reader toolbar fit within their cards. */
static int
verify_controls_fit(
	struct ml_window *mailer,
	int w0,
	int w1,
	int glass,
	const char *label)
{
	char name[160];
	int gap;
	int width;
	int x1;
	int x2;
	int w2;
	int sidebar_btn_w;
	int search_w;
	int tools_end;
	int archive_x;
	int delete_end;
	int fit_ok;

	/* Computes pane origins and widths matching view_layout_panes. */
	gap = 0;
	if (glass)
		gap = 10;
	width = (int)mailer->logical_width;
	x1 = w0 + gap;
	x2 = x1 + w1 + gap;
	w2 = width - x2;

	/* Checks sidebar buttons (New Message, Add Account, Get Mail) stay inside [0, w0]. */
	sidebar_btn_w = w0 - 28;
	fit_ok = 1;
	if (sidebar_btn_w < kl_button_width(&mailer->style, "New Message"))
		fit_ok = 0;
	if (sidebar_btn_w < kl_button_width(&mailer->style, "Add Account"))
		fit_ok = 0;
	if (sidebar_btn_w < kl_button_width(&mailer->style, "Get Mail"))
		fit_ok = 0;
	if (14 + sidebar_btn_w > w0)
		fit_ok = 0;
	(void)snprintf(name, sizeof(name), "%s: sidebar buttons fit inside card (%d)", label, w0);
	check(name, fit_ok);

	/* Checks message list search field stays inside [x1, x1 + w1] with ample input room. */
	search_w = w1 - 28;
	(void)snprintf(name, sizeof(name), "%s: search field fits inside list card (%d)", label, w1);
	check(name, search_w >= 148 && x1 + 14 + search_w <= x1 + w1);

	/* Checks reader Reply / Reply All / Forward buttons stay left of Archive / Delete inside [x2, x2 + w2]. */
	tools_end = x2 + 16;
	tools_end += kl_button_width(&mailer->style, "Reply") + 8;
	tools_end += kl_button_width(&mailer->style, "Reply All") + 8;
	tools_end += kl_button_width(&mailer->style, "Forward");
	archive_x = x2 + w2 - 16 - 2 * 42;
	delete_end = x2 + w2 - 16 - 42 + 36;
	(void)snprintf(name, sizeof(name), "%s: reader buttons fit without overlap (%d)", label, w2);
	check(name, tools_end + 8 <= archive_x && delete_end <= x2 + w2);

	/* Succeeded: control geometry checks finished. */
	return fit_ok;
}

/* Renders one untouched scene and compares its pixel SHA-256 against the pre-change baseline. */
static void
check_baseline_scene(
	const char *name,
	int width,
	int height,
	int glass,
	int opened,
	const char *expected_sha)
{
	struct ml_view view;
	struct kl_ui *ui;
	struct kl_canvas canvas;
	struct kl_style style;
	uint32_t *pixels;
	char actual_sha[65];
	char label[256];
	size_t count;
	int error;
	int same;

	/* Prepares fresh deterministic data, view, UI, and pixel buffer. */
	populate_store();
	error = ml_view_init(&view);
	check(name, error == 0);
	if (error != 0)
		return;
	view.glass = glass;
	view.opened = opened;

	ui = kl_ui_create();
	check(name, ui != NULL);
	if (ui == NULL) {
		ml_view_release(&view);
		return;
	}

	count = (size_t)width * (size_t)height;
	pixels = calloc(count, sizeof(uint32_t));
	check(name, pixels != NULL);
	if (pixels == NULL) {
		kl_ui_destroy(ui);
		ml_view_release(&view);
		return;
	}

	error = kl_canvas_init(&canvas, pixels, (size_t)width, width, height);
	check(name, error == 0);
	if (error != 0) {
		free(pixels);
		kl_ui_destroy(ui);
		ml_view_release(&view);
		return;
	}

	/* Draws one untouched frame at the fixed baseline timestamp and hashes all pixels. */
	style.canvas = &canvas;
	style.text = &test_font;
	style.theme = kl_theme_default();
	style.glass = glass;
	kl_ui_begin(ui, TEST_NOW_START);
	ml_view_draw(&view, ui, &style, width, height, TEST_NOW_START);
	(void)kl_ui_end(ui, TEST_NOW_START);
	hash_pixels(pixels, count, actual_sha);

	/* Compares the digest against the unmodified baseline view.c hash. */
	same = strcmp(actual_sha, expected_sha);
	(void)snprintf(label, sizeof(label), "baseline sha256 %s (got %s expect %s)", name, actual_sha, expected_sha);
	check(label, same == 0);

	/* Releases scene allocations. */
	kl_canvas_release(&canvas);
	free(pixels);
	kl_ui_destroy(ui);
	ml_view_release(&view);
}

/* Verifies untouched pixel identity at 1180, 1400, and 899 (list & reader), opaque & glass. */
static void
test_baseline_pixels(void)
{
	/* Checks all 8 baseline scenes against unmodified view.c digests. */
	check_baseline_scene("1180-opaque", 1180, 740, 0, 0, BASE_SHA_1180_OPAQUE);
	check_baseline_scene("1180-glass", 1180, 740, 1, 0, BASE_SHA_1180_GLASS);
	check_baseline_scene("1400-opaque", 1400, 740, 0, 0, BASE_SHA_1400_OPAQUE);
	check_baseline_scene("1400-glass", 1400, 740, 1, 0, BASE_SHA_1400_GLASS);
	check_baseline_scene("899-list-opaque", 899, 740, 0, 0, BASE_SHA_899_LIST_OPAQUE);
	check_baseline_scene("899-list-glass", 899, 740, 1, 0, BASE_SHA_899_LIST_GLASS);
	check_baseline_scene("899-reader-opaque", 899, 740, 0, 1, BASE_SHA_899_READER_OPAQUE);
	check_baseline_scene("899-reader-glass", 899, 740, 1, 1, BASE_SHA_899_READER_GLASS);
}

/* Tests dragging folders 220->300 and list 340->440, shrinking to 900, restoring, panels, and control bounds. */
static void
test_drag_panels_and_bounds(void)
{
	struct ml_window mailer;
	struct kl_glass_panel panels[ML_PANELS_MAX];
	size_t panel_count;
	int status;

	/* Part 1 (opaque 1180): 220->300, 340->440 (300+440+440=1180), shrink to 900, restore to 1180. */
	status = harness_init(&mailer, 1180U, 740U, 0);
	check("opaque drag init", status == 0);
	if (status != 0)
		return;
	harness_draw(&mailer);
	check("opaque 1180 initial widths",
	      pn_width(&mailer.view.panes, 0U) == 220 &&
	      pn_width(&mailer.view.panes, 1U) == 340);
	(void)verify_controls_fit(&mailer, 220, 340, 0, "opaque-1180-init");

	/* Drags folders border from 220 to 300. */
	drag_mouse(&mailer, 220.0, 300.0, 300.0, 300.0);
	check("opaque folders dragged to 300",
	      pn_width(&mailer.view.panes, 0U) == 300 &&
	      pn_width(&mailer.view.panes, 1U) == 340);
	(void)verify_controls_fit(&mailer, 300, 340, 0, "opaque-1180-f300");

	/* Drags list border from 340 to 440 (gap center is at 300 + 340 = 640). */
	drag_mouse(&mailer, 640.0, 300.0, 740.0, 300.0);
	check("opaque list dragged to 440",
	      pn_width(&mailer.view.panes, 0U) == 300 &&
	      pn_width(&mailer.view.panes, 1U) == 440);
	panel_count = ml_view_panels(&mailer.view, 1180, 740, panels, ML_PANELS_MAX);
	check("opaque 1180 panels match 300/440/440",
	      panel_count == 3U &&
	      panels[0].x == 0 && panels[0].width == 300 &&
	      panels[1].x == 300 && panels[1].width == 440 &&
	      panels[2].x == 740 && panels[2].width == 440);
	(void)verify_controls_fit(&mailer, 300, 440, 0, "opaque-1180-f300-l440");

	/* Shrinks window to 900: folders shrinks first to 180, then list to 280, reader stays 440. */
	harness_resize(&mailer, 900U, 740U);
	harness_draw(&mailer);
	check("opaque 900 shrunk widths",
	      pn_width(&mailer.view.panes, 0U) == 180 &&
	      pn_width(&mailer.view.panes, 1U) == 280);
	panel_count = ml_view_panels(&mailer.view, 900, 740, panels, ML_PANELS_MAX);
	check("opaque 900 panels match 180/280/440",
	      panel_count == 3U &&
	      panels[0].x == 0 && panels[0].width == 180 &&
	      panels[1].x == 180 && panels[1].width == 280 &&
	      panels[2].x == 460 && panels[2].width == 440);
	(void)verify_controls_fit(&mailer, 180, 280, 0, "opaque-900");

	/* Restores window to 1180: chosen widths 300 and 440 return intact. */
	harness_resize(&mailer, 1180U, 740U);
	harness_draw(&mailer);
	check("opaque 1180 restored widths 300 and 440",
	      pn_width(&mailer.view.panes, 0U) == 300 &&
	      pn_width(&mailer.view.panes, 1U) == 440);
	harness_release(&mailer);

	/* Part 2 (glass): drags folders 220->300, list 340->440 (at 1200 where 300+440+20+440=1200), shrinks to 900 (exact minimums 180/260/440), restores to 1180 and 1200. */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("glass drag init", status == 0);
	if (status != 0)
		return;
	harness_draw(&mailer);
	(void)verify_glass_cards_and_panels(&mailer, 220, 340, "glass-1180-init");
	(void)verify_controls_fit(&mailer, 220, 340, 1, "glass-1180-init");

	/* Drags folders border 220 -> 300 on 1180 glass. */
	drag_mouse(&mailer, 225.0, 300.0, 305.0, 300.0);
	check("glass 1180 folders dragged to 300",
	      pn_width(&mailer.view.panes, 0U) == 300 &&
	      pn_width(&mailer.view.panes, 1U) == 340);
	(void)verify_glass_cards_and_panels(&mailer, 300, 340, "glass-1180-f300");
	(void)verify_controls_fit(&mailer, 300, 340, 1, "glass-1180-f300");

	/* Drags list border on 1180 glass: capped at 420 to protect reader 440 (300+420+20+440=1180). */
	drag_mouse(&mailer, 655.0, 300.0, 775.0, 300.0);
	check("glass 1180 list capped at 420 protecting reader 440",
	      pn_width(&mailer.view.panes, 0U) == 300 &&
	      pn_width(&mailer.view.panes, 1U) == 420);
	(void)verify_glass_cards_and_panels(&mailer, 300, 420, "glass-1180-f300-l420");

	/* Widens to 1200 glass and drags list border to 440 (300+440+20+440=1200). */
	harness_resize(&mailer, 1200U, 740U);
	harness_draw(&mailer);
	drag_mouse(&mailer, 735.0, 300.0, 755.0, 300.0);
	check("glass 1200 list dragged to 440",
	      pn_width(&mailer.view.panes, 0U) == 300 &&
	      pn_width(&mailer.view.panes, 1U) == 440);
	(void)verify_glass_cards_and_panels(&mailer, 300, 440, "glass-1200-f300-l440");

	/* Shrinks to 900 glass: hits exact minimums 180 / 260 / 440 with 10px gaps. */
	harness_resize(&mailer, 900U, 740U);
	harness_draw(&mailer);
	check("glass 900 exact minimum widths 180 and 260",
	      pn_width(&mailer.view.panes, 0U) == 180 &&
	      pn_width(&mailer.view.panes, 1U) == 260);
	(void)verify_glass_cards_and_panels(&mailer, 180, 260, "glass-900-min");
	(void)verify_controls_fit(&mailer, 180, 260, 1, "glass-900-min");

	/* Restores to 1180 glass: folders absorbs 20px shortage (280), list stays 440, reader 440. */
	harness_resize(&mailer, 1180U, 740U);
	harness_draw(&mailer);
	check("glass 1180 restored with shrink order 280 and 440",
	      pn_width(&mailer.view.panes, 0U) == 280 &&
	      pn_width(&mailer.view.panes, 1U) == 440);
	(void)verify_glass_cards_and_panels(&mailer, 280, 440, "glass-1180-restored");

	/* Restores to 1200 glass: both chosen widths 300 and 440 return intact. */
	harness_resize(&mailer, 1200U, 740U);
	harness_draw(&mailer);
	check("glass 1200 restored chosen widths 300 and 440",
	      pn_width(&mailer.view.panes, 0U) == 300 &&
	      pn_width(&mailer.view.panes, 1U) == 440);
	(void)verify_glass_cards_and_panels(&mailer, 300, 440, "glass-1200-restored");
	harness_release(&mailer);
}

/* Verifies vertical finger motion on the list border scrolls the list while horizontal steals. */
static void
test_touch_vertical_scroll(void)
{
	struct ml_window mailer;
	struct kl_window_event ev;
	int status;
	int step;

	/* Opens 1180x740 glass: list card is [230, 570), gap 1 is [570, 580) (center 575, finger band [559, 591)). */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("touch scroll init", status == 0);
	if (status != 0)
		return;
	harness_draw(&mailer);

	/* Touches inside the outer 32-unit finger band on the list side (x=564) and drags vertically upward. */
	ev = ev_touch_down(1, 564.0, 360.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	for (step = 1; step <= 8; step++) {
		ev = ev_touch_motion(1, 564.0, 360.0 - (double)step * 18.0);
		ml_input(&mailer, &ev);
		harness_draw(&mailer);
	}
	ev = ev_touch_up(1);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);

	/* Vertical drag must leave list pane width unchanged and scroll the message list down. */
	check("touch vertical on list border keeps pane width",
	      pn_width(&mailer.view.panes, 1U) == 340);
	check("touch vertical on list border scrolls message list",
	      mailer.view.list_scroll.y > 40.0);

	/* Horizontal drag starting from the exact same x=564 steals the finger and widens the list pane. */
	test_now_us += 600000ULL;
	ev = ev_touch_down(2, 564.0, 360.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_touch_motion(2, 574.0, 360.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_touch_motion(2, 624.0, 360.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_touch_up(2);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	check("touch horizontal on list border steals and resizes list",
	      pn_width(&mailer.view.panes, 1U) == 400);

	harness_release(&mailer);
}

/* Verifies mid-body scroll ratio preservation (<= 5%) and no upward jump when widening near end. */
static void
test_reader_scroll_preservation(void)
{
	struct ml_window mailer;
	double h_narrow;
	double h_wide;
	double limit_narrow;
	double limit_wide;
	double y_mid_start;
	double ratio_before;
	double ratio_after;
	double ratio_back;
	double y_end_start;
	double y_end_after;
	int status;

	/* Opens 1180x740 opaque with message 0 (24-paragraph long wrapped body) selected. */
	status = harness_init(&mailer, 1180U, 740U, 0);
	check("reader scroll init", status == 0);
	if (status != 0)
		return;
	harness_draw(&mailer);

	/* Narrows reader to 440 by dragging folders to 300 and list to 440. */
	drag_mouse(&mailer, 220.0, 300.0, 300.0, 300.0);
	drag_mouse(&mailer, 640.0, 300.0, 740.0, 300.0);
	h_narrow = mailer.view.reader_scroll.content_height;
	limit_narrow = kl_scroll_limit_y(&mailer.view.reader_scroll);
	check("long body scrolls deeply at narrow width", h_narrow > 2500.0 && limit_narrow > 1500.0);

	/* Subtest A: scrolls to middle of the wrapped body, widens reader, checks ratio stays within 5%. */
	y_mid_start = h_narrow * 0.50;
	kl_scroll_move_to(&mailer.view.reader_scroll, 0.0, y_mid_start, 0, test_now_us);
	mailer.dirty = 1;
	harness_draw(&mailer);
	ratio_before = mailer.view.reader_scroll.y / h_narrow;

	/* Widens reader from 440 to 740 by dragging list 440->260 and folders 300->180. */
	drag_mouse(&mailer, 740.0, 300.0, 560.0, 300.0);
	drag_mouse(&mailer, 300.0, 300.0, 180.0, 300.0);
	h_wide = mailer.view.reader_scroll.content_height;
	limit_wide = kl_scroll_limit_y(&mailer.view.reader_scroll);
	check("widening reader significantly reduces wrapped height", h_wide < h_narrow * 0.80);
	ratio_after = mailer.view.reader_scroll.y / h_wide;
	check("mid-body scroll ratio preserved within 5% on widen",
	      fabs(ratio_after - ratio_before) <= 0.05);

	/* Narrows reader back to 440 and checks scroll ratio stays within 5%. */
	drag_mouse(&mailer, 180.0, 300.0, 300.0, 300.0);
	drag_mouse(&mailer, 560.0, 300.0, 740.0, 300.0);
	ratio_back = mailer.view.reader_scroll.y / mailer.view.reader_scroll.content_height;
	check("mid-body scroll ratio preserved within 5% on re-narrow",
	      fabs(ratio_back - ratio_before) <= 0.05);

	/* Subtest B: scrolls near the very end at narrow width (440), then widens to 740 in one resize. */
	y_end_start = limit_narrow - 10.0;
	kl_scroll_move_to(&mailer.view.reader_scroll, 0.0, y_end_start, 0, test_now_us);
	mailer.dirty = 1;
	harness_draw(&mailer);

	/* Widens window to 1480 so reader grows from 440 to 740 in a single frame. */
	harness_resize(&mailer, 1480U, 740U);
	harness_draw(&mailer);
	limit_wide = kl_scroll_limit_y(&mailer.view.reader_scroll);
	y_end_after = mailer.view.reader_scroll.y;
	check("widening near end of long body stays at bottom without jumping upward",
	      y_end_after >= limit_wide - 30.0);

	harness_release(&mailer);
}

/* Verifies gaps cannot be grabbed when hidden by form, narrow (<900), or modal question. */
static void
test_ungrabbable_states(void)
{
	struct ml_window mailer;
	struct kl_window_event ev;
	int status;

	/* Opens 1180x740 glass. */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("ungrabbable init", status == 0);
	if (status != 0)
		return;
	harness_draw(&mailer);

	/* Case 1: account form open -> list gap (pane 1 at x=575) is hidden and cannot be grabbed. */
	ml_view_action(&mailer.view, ML_ACTION_ADD_ACCOUNT, test_now_us);
	mailer.dirty = 1;
	harness_draw(&mailer);
	ev = ev_button(KL_BUTTON_LEFT, 1, 575.0, 300.0);
	ml_input(&mailer, &ev);
	ev = ev_motion(655.0, 300.0);
	ml_input(&mailer, &ev);
	check("form open: list gap cannot be grabbed",
	      mailer.view.panes.dragging == 0 &&
	      mailer.view.panes.panes[1].chosen == 0 &&
	      pn_width(&mailer.view.panes, 1U) == 0);
	ev = ev_button(KL_BUTTON_LEFT, 0, 655.0, 300.0);
	ml_input(&mailer, &ev);
	ml_view_action(&mailer.view, ML_ACTION_CANCEL, test_now_us);
	mailer.dirty = 1;
	harness_draw(&mailer);

	/* Case 2: narrow window (<900) -> neither gap 0 nor gap 1 can be grabbed. */
	harness_resize(&mailer, 899U, 740U);
	harness_draw(&mailer);
	ev = ev_button(KL_BUTTON_LEFT, 1, 225.0, 300.0);
	ml_input(&mailer, &ev);
	ev = ev_motion(305.0, 300.0);
	ml_input(&mailer, &ev);
	check("narrow <900: folders gap cannot be grabbed",
	      mailer.view.panes.dragging == 0 &&
	      mailer.view.panes.panes[0].chosen == 0);
	ev = ev_button(KL_BUTTON_LEFT, 0, 305.0, 300.0);
	ml_input(&mailer, &ev);

	ev = ev_button(KL_BUTTON_LEFT, 1, 575.0, 300.0);
	ml_input(&mailer, &ev);
	ev = ev_motion(655.0, 300.0);
	ml_input(&mailer, &ev);
	check("narrow <900: list gap cannot be grabbed",
	      mailer.view.panes.dragging == 0 &&
	      mailer.view.panes.panes[1].chosen == 0);
	ev = ev_button(KL_BUTTON_LEFT, 0, 655.0, 300.0);
	ml_input(&mailer, &ev);

	/* Case 3: modal question open at wide 1180 -> neither gap can be grabbed. */
	harness_resize(&mailer, 1180U, 740U);
	harness_draw(&mailer);
	ml_view_ask(&mailer.view, ML_QUESTION_TRUST, "Trust certificate?", "Server fingerprint");
	mailer.dirty = 1;
	harness_draw(&mailer);
	ev = ev_button(KL_BUTTON_LEFT, 1, 225.0, 300.0);
	ml_input(&mailer, &ev);
	ev = ev_motion(305.0, 300.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	check("question open: folders gap cannot be grabbed",
	      mailer.view.panes.dragging == 0 &&
	      pn_width(&mailer.view.panes, 0U) == 220);
	ev = ev_button(KL_BUTTON_LEFT, 0, 305.0, 300.0);
	ml_input(&mailer, &ev);

	ev = ev_button(KL_BUTTON_LEFT, 1, 575.0, 300.0);
	ml_input(&mailer, &ev);
	ev = ev_motion(655.0, 300.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	check("question open: list gap cannot be grabbed",
	      mailer.view.panes.dragging == 0 &&
	      pn_width(&mailer.view.panes, 1U) == 340);
	ev = ev_button(KL_BUTTON_LEFT, 0, 655.0, 300.0);
	ml_input(&mailer, &ev);

	harness_release(&mailer);
}

/* Verifies a question arriving mid-drag ends the drag so motion after answering does not resize. */
static void
test_question_interrupts_drag(void)
{
	struct ml_window mailer;
	struct kl_window_event ev;
	int width_after_answer;
	int status;

	/* Opens 1180x740 glass and begins dragging the folders border from 220 to 280. */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("question-mid-drag init", status == 0);
	if (status != 0)
		return;
	harness_draw(&mailer);

	ev = ev_motion(225.0, 300.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_button(KL_BUTTON_LEFT, 1, 225.0, 300.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_motion(285.0, 300.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	check("question-mid-drag: drag active at 280 before question",
	      mailer.view.panes.dragging == 1 &&
	      pn_width(&mailer.view.panes, 0U) == 280);

	/* Certificate question pops up asynchronously while the left button is still held. */
	ml_view_ask(&mailer.view, ML_QUESTION_TRUST, "Trust certificate?", "Server fingerprint");
	mailer.dirty = 1;
	harness_draw(&mailer);

	/* User releases the button while the question is showing. */
	ev = ev_button(KL_BUTTON_LEFT, 0, 285.0, 300.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);

	/* User answers the question via Enter (handled by dialog_ui -> kl_dialog). */
	ev = ev_key(KL_KEY_ENTER, 1, 0U);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_key(KL_KEY_ENTER, 0, 0U);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	check("question-mid-drag: question closed after answer",
	      mailer.view.question == ML_QUESTION_NONE);

	/* Records width after question closes, then moves pointer without any button held. */
	width_after_answer = pn_width(&mailer.view.panes, 0U);
	ev = ev_motion(355.0, 300.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	check("question-mid-drag: moving pointer after answer keeps width unchanged",
	      mailer.view.panes.dragging == 0 &&
	      pn_width(&mailer.view.panes, 0U) == width_after_answer);

	harness_release(&mailer);
}

/* Verifies Tab order (folders -> gap 0 -> list -> gap 1 -> reader buttons) and key resizing. */
static void
test_tab_order_and_keys(void)
{
	struct ml_window mailer;
	struct kl_window_event ev;
	int step;
	int step_sidebar_get;
	int step_gap0;
	int step_search;
	int step_gap1;
	int step_reader_reply;
	int wait_ms;
	int status;

	/* Opens 1180x740 glass with cleared focus. */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("tab order init", status == 0);
	if (status != 0)
		return;
	kl_ui_clear_focus(mailer.ui);
	harness_draw(&mailer);

	/* Steps through focus stops with Tab and records where each section is reached. */
	step_sidebar_get = -1;
	step_gap0 = -1;
	step_search = -1;
	step_gap1 = -1;
	step_reader_reply = -1;
	for (step = 0; step < 40; step++) {
		ev = ev_key(KL_KEY_TAB, 1, 0U);
		ml_input(&mailer, &ev);
		harness_draw(&mailer);
		ev = ev_key(KL_KEY_TAB, 0, 0U);
		ml_input(&mailer, &ev);
		harness_draw(&mailer);

		if (step_sidebar_get < 0 && kl_ui_has_focus(mailer.ui, TEST_ID_GET, 0U))
			step_sidebar_get = step;
		if (step_gap0 < 0 && kl_ui_has_focus(mailer.ui, TEST_ID_PANE, 0U))
			step_gap0 = step;
		if (step_search < 0 && kl_ui_has_focus(mailer.ui, TEST_ID_SEARCH, 0U))
			step_search = step;
		if (step_gap1 < 0 && kl_ui_has_focus(mailer.ui, TEST_ID_PANE + 1U, 0U))
			step_gap1 = step;
		if (step_reader_reply < 0 && kl_ui_has_focus(mailer.ui, TEST_ID_TOOL, 0U))
			step_reader_reply = step;
	}

	/* Verifies strict left-to-right Tab order across panes and both gaps. */
	check("tab order reaches all five regions",
	      step_sidebar_get >= 0 &&
	      step_gap0 >= 0 &&
	      step_search >= 0 &&
	      step_gap1 >= 0 &&
	      step_reader_reply >= 0);
	check("tab order is folders -> gap 0 -> list -> gap 1 -> reader buttons",
	      step_sidebar_get < step_gap0 &&
	      step_gap0 < step_search &&
	      step_search < step_gap1 &&
	      step_gap1 < step_reader_reply);

	/* Focuses gap 0 and tests Right (+8), Shift+Right (+40), and Enter reset via pn_wait/pn_tick. */
	kl_ui_set_focus(mailer.ui, TEST_ID_PANE, 0U);
	mailer.dirty = 1;
	harness_draw(&mailer);

	ev = ev_key(KL_KEY_RIGHT, 1, 0U);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	harness_draw(&mailer);
	check("key Right widens folders from 220 to 228",
	      pn_width(&mailer.view.panes, 0U) == 228);

	ev = ev_key(KL_KEY_RIGHT, 1, KL_MOD_SHIFT);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	harness_draw(&mailer);
	check("key Shift+Right widens folders from 228 to 268",
	      pn_width(&mailer.view.panes, 0U) == 268);

	ev = ev_key(KL_KEY_ENTER, 1, 0U);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	wait_ms = ml_wait(&mailer, test_now_us);
	check("Enter reset schedules immediate ml_wait", wait_ms == 0);
	harness_tick_and_draw(&mailer);
	check("Enter resets folders back to 220",
	      pn_width(&mailer.view.panes, 0U) == 220);

	harness_release(&mailer);
}

/* Verifies dragging a gap while composing keeps Subject field focus, text, and buttons_held == 0. */
static void
test_compose_focus_preserved(void)
{
	struct ml_window mailer;
	struct kl_window_event ev;
	unsigned held_during_drag;
	int status;

	/* Opens 1180x740 glass and starts composing a new message. */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("compose focus init", status == 0);
	if (status != 0)
		return;
	ml_view_action(&mailer.view, ML_ACTION_NEW, test_now_us);
	mailer.dirty = 1;
	harness_draw(&mailer);

	/* Clicks the Subject field (reader x=580, field x=580+24+70=674, y=56+10+80=146) and types text + preedit. */
	ev = ev_button(KL_BUTTON_LEFT, 1, 720.0, 160.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_button(KL_BUTTON_LEFT, 0, 720.0, 160.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);

	ev = ev_text_commit("Draft");
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_text_preedit("ing");
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	check("compose subject has focus and text before drag",
	      kl_ui_has_focus(mailer.ui, TEST_ID_SUBJECT, 0U) != 0 &&
	      strcmp(mailer.view.subject.text, "Draft") == 0);

	/* Presses and drags gap 1 (x=575 -> x=625) while Subject holds focus. */
	ev = ev_motion(575.0, 300.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_button(KL_BUTTON_LEFT, 1, 575.0, 300.0);
	ml_input(&mailer, &ev);
	held_during_drag = mailer.buttons_held;
	harness_draw(&mailer);
	ev = ev_motion(625.0, 300.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_button(KL_BUTTON_LEFT, 0, 625.0, 300.0);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);

	/* Verifies pane resized, buttons_held stayed 0, focus stayed on Subject, and typing still appends. */
	check("compose drag resized list pane to 390",
	      pn_width(&mailer.view.panes, 1U) == 390);
	check("compose drag did not increment buttons_held",
	      held_during_drag == 0U && mailer.buttons_held == 0U);
	check("compose drag preserved Subject focus and text",
	      kl_ui_has_focus(mailer.ui, TEST_ID_SUBJECT, 0U) != 0 &&
	      strcmp(mailer.view.subject.text, "Draft") == 0);

	ev = ev_text_commit("!");
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	check("compose Subject still accepts text after drag",
	      strcmp(mailer.view.subject.text, "Draft!") == 0);

	/* Also checks key typing (H, I) reaches Subject cleanly. */
	ev = ev_key(TEST_KEY_H, 1, 0U);
	ml_input(&mailer, &ev);
	ev = ev_key(TEST_KEY_H, 0, 0U);
	ml_input(&mailer, &ev);
	ev = ev_key(TEST_KEY_I, 1, 0U);
	ml_input(&mailer, &ev);
	ev = ev_key(TEST_KEY_I, 0, 0U);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	harness_draw(&mailer);
	check("compose Subject still receives keys after drag",
	      strcmp(mailer.view.subject.text, "Draft!hi") == 0);

	harness_release(&mailer);
}

/* Verifies Cancel of a new message is followed by a frame without it, with no other input. */
static void
test_compose_cancel_drawn(void)
{
	struct ml_window mailer;
	struct kl_window_event ev;
	int status;

	/* Starts a new message in an 1180x740 window. */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("compose cancel init", status == 0);
	if (status != 0)
		return;
	ml_view_action(&mailer.view, ML_ACTION_NEW, test_now_us);
	mailer.dirty = 1;
	harness_draw(&mailer);
	harness_draw(&mailer);
	check("compose open and settled", mailer.view.composing && !mailer.dirty);

	/* Clicks Cancel, left of Send at the top right. */
	ev = ev_button(KL_BUTTON_LEFT, 1, TEST_CANCEL_X, TEST_CANCEL_Y);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_button(KL_BUTTON_LEFT, 0, TEST_CANCEL_X, TEST_CANCEL_Y);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	check("compose Cancel closes the message", !mailer.view.composing);

	/* The frame that took the click showed the message still: another is due, and only one. */
	check("compose Cancel wants another frame", mailer.dirty && ml_wait(&mailer, test_now_us) == 0);
	harness_draw(&mailer);
	check("compose Cancel settles after it", !mailer.dirty);

	harness_release(&mailer);
}

/* Verifies a row chosen on the page of a new account is followed by a frame with the form, with no other input. */
static void
test_services_choice_drawn(void)
{
	struct ml_window mailer;
	struct kl_window_event ev;
	unsigned rows;
	double y;
	int status;

	/* Opens the page of a new account. */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("services init", status == 0);
	if (status != 0)
		return;
	ml_view_action(&mailer.view, ML_ACTION_ADD_ACCOUNT, test_now_us);
	mailer.dirty = 1;
	harness_draw(&mailer);
	harness_draw(&mailer);
	check("services open and settled", mailer.view.choosing && !mailer.dirty);

	/* Clicks the last row, Other (IMAP). */
	y = TEST_ROW_Y - TEST_ROW_STEP;
	for (rows = mailer.view.offered_rows; rows != 0U; rows &= rows - 1U)
		y += TEST_ROW_STEP;
	ev = ev_button(KL_BUTTON_LEFT, 1, TEST_ROW_X, y);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	ev = ev_button(KL_BUTTON_LEFT, 0, TEST_ROW_X, y);
	ml_input(&mailer, &ev);
	harness_draw(&mailer);
	check("services row opens the form", mailer.view.adding && !mailer.view.choosing);
	check("services row wants another frame", mailer.dirty && ml_wait(&mailer, test_now_us) == 0);
	harness_draw(&mailer);
	check("services row settles after it", !mailer.dirty);

	harness_release(&mailer);
}

/* Verifies saving and loading chosen widths through mailer.conf, drag reports, and guide mode. */
static void
test_persistence_and_report(void)
{
	struct ml_window mailer;
	struct ml_window reloaded;
	struct ml_window reloaded2;
	struct pn_report report;
	struct kl_window_event ev;
	unsigned whole_during_guide;
	unsigned parts_during_guide;
	int ready;
	int status;

	/* Drags folders to 290 and checks pn_take_report before saving. */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("persistence init", status == 0);
	if (status != 0)
		return;
	harness_draw(&mailer);
	drag_mouse(&mailer, 225.0, 300.0, 295.0, 300.0);

	ready = pn_take_report(&mailer.view.panes, &report);
	check("drag report ready with expected fields",
	      ready == 1 &&
	      report.index == 0U &&
	      report.from == 220 &&
	      report.to == 290 &&
	      strcmp(report.way, "live") == 0 &&
	      report.frames > 0U);

	/* Drags list to 410, logs via ml_panes_report, and saves via ml_panes_save. */
	drag_mouse(&mailer, 645.0, 300.0, 715.0, 300.0);
	ml_panes_report(&mailer);
	ml_panes_save(&mailer, test_now_us, 0);
	harness_release(&mailer);

	/* Opens a fresh window, loads saved widths, and verifies both persisted. */
	status = harness_init(&reloaded, 1180U, 740U, 1);
	check("persistence reload init", status == 0);
	if (status != 0)
		return;
	pn_keep_load(&reloaded.view.panes, "mailer");
	harness_draw(&reloaded);
	check("reloaded mailer restores folders 290 and list 410",
	      pn_width(&reloaded.view.panes, 0U) == 290 &&
	      pn_width(&reloaded.view.panes, 1U) == 410);

	/* Double-clicks folders gap to reset it and saves the reset. */
	test_now_us += 600000ULL;
	ev = ev_button(KL_BUTTON_LEFT, 1, 295.0, 300.0);
	ml_input(&reloaded, &ev);
	ev = ev_button(KL_BUTTON_LEFT, 0, 295.0, 300.0);
	ml_input(&reloaded, &ev);
	test_now_us += 100000ULL;
	ev = ev_button(KL_BUTTON_LEFT, 1, 295.0, 300.0);
	ml_input(&reloaded, &ev);
	ev = ev_button(KL_BUTTON_LEFT, 0, 295.0, 300.0);
	ml_input(&reloaded, &ev);
	harness_draw(&reloaded);
	ml_panes_save(&reloaded, test_now_us, 1);
	check("double-click resets folders to 220 while list stays 410",
	      pn_width(&reloaded.view.panes, 0U) == 220 &&
	      pn_width(&reloaded.view.panes, 1U) == 410);
	harness_release(&reloaded);

	/* Verifies reset persisted on a subsequent load and exercises slow-frame guide drag. */
	status = harness_init(&reloaded2, 1180U, 740U, 1);
	check("persistence reload2 init", status == 0);
	if (status != 0)
		return;
	pn_keep_load(&reloaded2.view.panes, "mailer");
	test_frame_cost_us = 50000ULL;
	harness_draw(&reloaded2);
	check("second reload keeps folders default 220 and list 410",
	      pn_width(&reloaded2.view.panes, 0U) == 220 &&
	      pn_width(&reloaded2.view.panes, 1U) == 410);

	/* Preceding 50 ms whole frame puts the next drag into guide mode using partial draws. */
	test_frame_cost_us = 5000ULL;
	test_now_us += 600000ULL;
	ev = ev_button(KL_BUTTON_LEFT, 1, 225.0, 300.0);
	ml_input(&reloaded2, &ev);
	harness_draw(&reloaded2);
	test_present_whole = 0U;
	test_present_parts = 0U;
	ev = ev_motion(265.0, 300.0);
	ml_input(&reloaded2, &ev);
	harness_draw(&reloaded2);
	ev = ev_motion(305.0, 300.0);
	ml_input(&reloaded2, &ev);
	harness_draw(&reloaded2);
	whole_during_guide = test_present_whole;
	parts_during_guide = test_present_parts;
	check("guide drag uses partial redraws without whole redraws",
	      whole_during_guide == 0U &&
	      parts_during_guide >= 2U &&
	      pn_width(&reloaded2.view.panes, 0U) == 220);

	/* Releasing commits the guide width in one whole frame and emits a guide report. */
	ev = ev_button(KL_BUTTON_LEFT, 0, 305.0, 300.0);
	ml_input(&reloaded2, &ev);
	harness_draw(&reloaded2);
	ready = pn_take_report(&reloaded2.view.panes, &report);
	check("guide drag release commits width 300 with guide report",
	      pn_width(&reloaded2.view.panes, 0U) == 300 &&
	      test_present_whole == 1U &&
	      ready == 1 &&
	      strcmp(report.way, "guide") == 0 &&
	      report.from == 220 &&
	      report.to == 300 &&
	      report.whole_us == 50000ULL);
	harness_release(&reloaded2);
}

/* Writes a file's whole text. */
static void
write_text(
	const char *path,
	const char *text)
{
	FILE *file;

	/* Opens the file anew. */
	file = fopen(path, "w");
	check("test file opens for writing", file != NULL);
	if (file == NULL)
		return;

	/* Writes the text and closes the file. */
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Reads a file's text into a string; returns its length (0 for no file). */
static size_t
read_text(
	const char *path,
	char *text,
	size_t capacity)
{
	FILE *file;
	size_t length;

	/* A missing file is an empty text. */
	text[0] = '\0';
	file = fopen(path, "r");
	if (file == NULL)
		return 0U;

	/* Reads what fits and ends the string. */
	length = fread(text, 1U, capacity - 1U, file);
	text[length] = '\0';
	(void)fclose(file);

	/* Succeeded: the file's text is read. */
	return length;
}

/* Counts the lines of a text that start with the given words. */
static unsigned
count_lines(
	const char *text,
	const char *start)
{
	const char *line;
	size_t length;
	unsigned count;
	int differs;

	/* Looks at each line in turn. */
	length = strlen(start);
	count = 0U;
	line = text;
	while (line != NULL && line[0] != '\0') {
		differs = strncmp(line, start, length);
		if (differs == 0)
			count++;
		line = strchr(line, '\n');
		if (line != NULL)
			line++;
	}

	/* Succeeded: the number of such lines. */
	return count;
}

/* The servers of a new account whose form leaves them out: by the address's domain, and iCloud's own. */
static void
test_form_servers(void)
{
	static const struct {
		const char *address;
		const char *imap;
		const char *imap_host;
		const char *smtp_host;
		unsigned smtp_port;
		int smtp_secure;
	} table[] = {
		{ "kei@icloud.com", "", "imap.mail.me.com", "smtp.mail.me.com", 587U, 0 },
		{ "kei@Me.com", "", "imap.mail.me.com", "smtp.mail.me.com", 587U, 0 },
		{ "kei@mac.com", "", "imap.mail.me.com", "smtp.mail.me.com", 587U, 0 },
		{ "kei@icloud.com", "mine.example.net", "mine.example.net", "smtp.mail.me.com", 587U, 0 },
		{ "kei@icloud.com.example.net", "", "imap.icloud.com.example.net", "smtp.icloud.com.example.net", 465U, 1 },
		{ "kei@example.net", "", "imap.example.net", "smtp.example.net", 465U, 1 }
	};
	struct ml_account_config config;
	struct ml_window mailer;
	size_t index;
	int status;
	int imap;
	int smtp;
	int user;

	/* The form of a new account. */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("form servers init", status == 0);
	if (status != 0)
		return;
	kl_field_set(&mailer.view.setup_password, "word");

	/* Each address, with the servers left out (but one). */
	for (index = 0; index < sizeof(table) / sizeof(table[0]); index++) {
		kl_field_set(&mailer.view.setup_address, table[index].address);
		kl_field_set(&mailer.view.setup_imap, table[index].imap);
		status = ml_form_config(&mailer, &config);
		imap = strcmp(config.imap.host, table[index].imap_host);
		smtp = strcmp(config.smtp.host, table[index].smtp_host);
		user = strcmp(config.user, table[index].address);
		check("form servers read", status == 0 && user == 0);
		check("form imap", imap == 0 && config.imap.port == 993U && config.imap.secure);
		check("form smtp", smtp == 0 && config.smtp.port == table[index].smtp_port && config.smtp.secure == table[index].smtp_secure);
	}
	harness_release(&mailer);
}

/*
 * Verifies that saving the accounts keeps the pane widths and the other lines
 * of mailer.conf, and does not overwrite a file it cannot read.
 */
static void
test_account_save_keeps_lines(
	const char *home)
{
	struct ml_account_config accounts[2];
	struct ml_account_config loaded[ML_ACCOUNTS_MAX];
	struct ml_window mailer;
	struct ml_window reloaded;
	static char before[131072];
	static char after[131072];
	static char large[70000];
	char own_home[ML_PATH_MAX];
	char folder[ML_PATH_MAX];
	char path[ML_PATH_MAX + 16U];
	size_t count;
	int status;
	int error;

	/* A home of its own, with an earlier version's file that holds a password line. */
	(void)snprintf(own_home, sizeof(own_home), "%s/account-save", home);
	(void)mkdir(own_home, 0700);
	error = setenv("HOME", own_home, 1);
	check("account save home set", error == 0);
	error = ml_config_folder(folder, sizeof(folder));
	check("account save config folder", error == 0);
	(void)snprintf(path, sizeof(path), "%s/mailer.conf", folder);
	write_text(path,
	    "# kept comment\n"
	    "name=before-any-account\n"
	    "account\n"
	    "name=Old\n"
	    "address=old@example.org\n"
	    "user=old\n"
	    "password=hunter2\n"
	    "imap=imap.example.org:993\n"
	    "smtp=smtp.example.org:465\n"
	    "imap_pin=aa\n"
	    "smtp_pin=bb\n"
	    "colour=blue\n");

	/* The user resizes both panes, which writes their widths into the same file. */
	status = harness_init(&mailer, 1180U, 740U, 1);
	check("account save init", status == 0);
	if (status != 0)
		return;
	harness_draw(&mailer);
	drag_mouse(&mailer, 225.0, 300.0, 295.0, 300.0);
	drag_mouse(&mailer, 645.0, 300.0, 715.0, 300.0);
	ml_panes_save(&mailer, test_now_us, 1);
	harness_release(&mailer);
	(void)read_text(path, before, sizeof(before));
	check("widths are in mailer.conf before the account save",
	      count_lines(before, "pane.folders=290") == 1U &&
	      count_lines(before, "pane.messages=410") == 1U);

	/* Saves two accounts, as adding or editing one does. */
	memset(accounts, 0, sizeof(accounts));
	(void)snprintf(accounts[0].name, sizeof(accounts[0].name), "First");
	(void)snprintf(accounts[0].address, sizeof(accounts[0].address), "first@example.org");
	(void)snprintf(accounts[1].name, sizeof(accounts[1].name), "Second");
	(void)snprintf(accounts[1].address, sizeof(accounts[1].address), "second@example.org");
	error = ml_accounts_save(folder, accounts, 2U);
	check("account save succeeds", error == 0);
	(void)read_text(path, after, sizeof(after));
	check("account save keeps the pane widths",
	      count_lines(after, "pane.folders=290") == 1U &&
	      count_lines(after, "pane.messages=410") == 1U);
	check("account save keeps unknown keys and other lines",
	      count_lines(after, "colour=blue") == 1U &&
	      count_lines(after, "# kept comment") == 1U &&
	      count_lines(after, "name=before-any-account") == 1U);
	check("account save writes each account once",
	      count_lines(after, "account\n") == 2U &&
	      count_lines(after, "name=") == 3U &&
	      count_lines(after, "address=") == 2U &&
	      count_lines(after, "imap=") == 2U &&
	      count_lines(after, "imap_pin=") == 0U &&
	      strstr(after, "old@example.org") == NULL);
	check("account save drops a password line",
	      count_lines(after, "password") == 0U &&
	      strstr(after, "hunter2") == NULL);

	/* Saving again changes nothing. */
	error = ml_accounts_save(folder, accounts, 2U);
	(void)read_text(path, before, sizeof(before));
	check("second account save leaves the same file",
	      error == 0 && strcmp(before, after) == 0);

	/* Reading again gives both widths and both accounts, the line before them not taken. */
	status = harness_init(&reloaded, 1180U, 740U, 1);
	check("account save reload init", status == 0);
	if (status != 0)
		return;
	pn_keep_load(&reloaded.view.panes, "mailer");
	harness_draw(&reloaded);
	check("widths survive an account save and a reload",
	      pn_width(&reloaded.view.panes, 0U) == 290 &&
	      pn_width(&reloaded.view.panes, 1U) == 410);
	harness_release(&reloaded);
	error = ml_accounts_load(folder, loaded, ML_ACCOUNTS_MAX, &count);
	check("accounts read back after the save",
	      error == 0 && count == 2U &&
	      strcmp(loaded[0].name, "First") == 0 &&
	      strcmp(loaded[1].address, "second@example.org") == 0);

	/* A file that cannot be read is not replaced (root reads any file). */
	if (getuid() != 0) {
		(void)chmod(path, 0);
		error = ml_accounts_save(folder, accounts, 1U);
		(void)chmod(path, 0600);
		(void)read_text(path, before, sizeof(before));
		check("unreadable file makes the save fail and stays",
		      error == EACCES && strcmp(before, after) == 0);
	}

	/* A file too large to be read back whole is not replaced. */
	memset(large, 'x', sizeof(large) - 1U);
	large[sizeof(large) - 1U] = '\0';
	write_text(path, large);
	error = ml_accounts_save(folder, accounts, 1U);
	(void)read_text(path, before, sizeof(before));
	check("too large file makes the save fail and stays",
	      error == E2BIG && strcmp(before, large) == 0);
}

/* Runs one round of ml_loop, so that the loop itself passes the pointer's shape. */
static void
run_round(
	struct ml_window *mailer)
{
	/* The dispatch lets one round run, and then ends the loop. */
	test_rounds_left = 1U;
	test_cursor = TEST_NO_CURSOR;
	test_now_us += 16000ULL;
	(void)ml_loop(mailer, 0U);
}

/* Checks that the loop passes the shape of the gap under the pointer. */
static void
test_pointer_shape(void)
{
	static struct ml_window mailer;
	struct kl_window_event event;
	int status;

	/* An opaque window: the folders' gap stands at 220 and the list's at 560. */
	status = harness_init(&mailer, 1180U, 740U, 0);
	check("pointer shape init", status == 0);
	if (status != 0)
		return;
	harness_draw(&mailer);

	/* Each gap asks for the left and right arrows. */
	event = ev_motion(220.0, 300.0);
	ml_input(&mailer, &event);
	run_round(&mailer);
	check("pointer over the folders gap", test_cursor == KL_CURSOR_RESIZE_WIDTH);
	event = ev_motion(560.0, 300.0);
	ml_input(&mailer, &event);
	run_round(&mailer);
	check("pointer over the list gap", test_cursor == KL_CURSOR_RESIZE_WIDTH);

	/* A drag keeps the shape away from the gap. */
	event = ev_button(KL_BUTTON_LEFT, 1, 560.0, 300.0);
	ml_input(&mailer, &event);
	event = ev_motion(1000.0, 300.0);
	ml_input(&mailer, &event);
	run_round(&mailer);
	check("pointer keeps the shape while dragging", test_cursor == KL_CURSOR_RESIZE_WIDTH);
	event = ev_button(KL_BUTTON_LEFT, 0, 1000.0, 300.0);
	ml_input(&mailer, &event);
	run_round(&mailer);
	check("pointer released away from the gap", test_cursor == KL_CURSOR_ARROW);

	/* Over the reader there is no gap. */
	event = ev_motion(900.0, 300.0);
	ml_input(&mailer, &event);
	run_round(&mailer);
	check("pointer over the reader", test_cursor == KL_CURSOR_ARROW);
	harness_release(&mailer);
}
