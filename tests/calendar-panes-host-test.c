/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Exercises Calendar's resizable side panes (both view.c and main.c) on the
 * host against libkeiland's canvas, text, widgets, input, and settings.
 *
 * Checks the cards, the ground and the colors of the pictures at 1280, 1600, 1019
 * (normal and with the overlay editor open), and 759; interactive mouse,
 * touch, and keyboard resizing for both panes; threshold and shrink-order
 * widths (1040, 1020, 1019, 760, 759); card and glass panel agreement across
 * month, week, and day views; topbar non-overlap at 544/536; narrow 280 panel
 * layout; scroll preservation across width changes; editor text and focus
 * preservation during drags; non-interference between kind-card drags and gap
 * drags (including touch drag on a card followed by outer-band touch resize);
 * guide-mode whole-frame counting after a 200 ms frame; and settings
 * persistence under an isolated HOME.
 *
 *     calendar-panes-host-test FONT FALLBACK STORE_DIR
 *
 * The last line is "calendar-panes-host-test: PASS" or "FAIL (n)".
 */

#define main cal_app_main
#include "userland/desktop/calendar/main.c"
#undef main

#include "userland/desktop/calendar/side.h"

#include "userland/desktop/libkeiland/settings-private.h"

#include <math.h>

/* Key codes and widget identifiers used in keyboard focus and editor checks. */
#define TEST_KEY_TAB		15U
#define TEST_KEY_A		30U
#define TEST_KEY_X		45U
#define TEST_ID_TODAY		3U
#define TEST_ID_MEMO_TEXT	15U
#define TEST_ID_EDIT_TITLE	17U

/* Window height shared across the layout and the picture checks. */
#define TEST_HEIGHT		800

/* The pictures' gaps between the cards, as drawn on the desktop's ground and on glass. */
#define TEST_GAP_OPAQUE		12
#define TEST_GAP_GLASS		8

/* The room of a day's number at its cell's corner, and how much of it the number's ink fills at least. */
#define TEST_NUMBER_ROOM	28
#define TEST_NUMBER_INK		8U

/* How far a color's leading part stands over the others in a colored number. */
#define TEST_TINT		60

/* The pointer shape last passed to kl_window_set_cursor, or TEST_NO_CURSOR before any. */
#define TEST_NO_CURSOR	99U
static unsigned stub_cursor = TEST_NO_CURSOR;

/* Rounds of cal_loop left before the stub dispatch ends the loop. */
static unsigned stub_rounds_left;

/* The name of the step back in the window's menu last set, and what the menu opened last held: its rows, that name, and its place. */
static char stub_menu_back[64];
static char stub_popup_back[64];
static size_t stub_popup_count;
static int stub_popup_x;
static int stub_popup_y;

/* Virtual clock, window size, glass state, and present counters for the stub window. */
static uint64_t stub_now_us = 1000000000ULL;
static uint64_t stub_frame_cost_us;
static uint32_t stub_width = 1280U;
static uint32_t stub_height = 800U;
static int stub_see_through;
static unsigned stub_whole_presents;
static unsigned stub_part_presents;
static struct kl_glass_panel stub_glass_panels[CAL_PANELS_MAX];
static size_t stub_glass_count;

/* Global check and failure counts and shared font / store paths. */
static unsigned test_checks;
static unsigned test_failures;
static struct kl_text test_text;
static const char *test_store_root;
static unsigned test_store_seq;

/*
 * Wayland-free host kl_settings instance backed by settings-cache.c and
 * settings-app.c under the test script's isolated HOME.
 */
struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
	uint32_t next_request;
};

/* Stub window and application hooks used when driving main.c on the host. */
unsigned kl_appearance_get(const struct kl_appearance *appearance);
uint64_t kl_clock_us(void);
struct kl_app *kl_app_open(const struct kl_app_options *options);
void kl_app_close(struct kl_app *app);
int kl_app_dispatch(struct kl_app *app, int timeout_ms);
int kl_app_take(struct kl_app *app, struct kl_app_event *event);
int kl_app_notify(struct kl_app *app, const char *title, const char *body);
int kl_app_post(struct kl_app *app, uint32_t code, void *data);
struct kl_window *kl_app_window_create(struct kl_app *app, const struct kl_window_options *options);
int kl_window_accept_drops(struct kl_window *window, unsigned types);
int kl_window_follow_scale(struct kl_window *window);
unsigned kl_window_scale(const struct kl_window *window);
int kl_window_set_pacing(struct kl_window *window, unsigned flags, unsigned max_fps);
int kl_window_set_menu(struct kl_window *window, const struct kl_menu_entry *entries, size_t count);
int kl_window_popup_menu(struct kl_window *window, const struct kl_menu_entry *entries, size_t count, int x, int y);
int kl_window_set_action_state(struct kl_window *window, uint32_t action, unsigned state);
int kl_window_present_resize(struct kl_window *window, uint32_t *width, uint32_t *height);
int kl_window_see_through(const struct kl_window *window);
int kl_window_frame_wait(const struct kl_window *window, uint64_t now_us);
int kl_window_present_parts(struct kl_window *window, const uint32_t *pixels, size_t stride, const struct kl_rect *parts, unsigned count);
void kl_window_present_times(const struct kl_window *window, struct kl_present_times *times);
int kl_window_set_glass(struct kl_window *window, const struct kl_glass_panel *panels, size_t count);
void kl_window_answer_drop(struct kl_window *window, unsigned actions, unsigned preferred);
int kl_window_receive_drop(struct kl_window *window, char **data, size_t *length, unsigned *type);
void kl_window_finish_drop(struct kl_window *window, unsigned action);
void kl_ui_window_text(struct kl_ui *ui, struct kl_window *window);

/* Test helpers and test case forward declarations. */
static void test_expect(const char *name, int ok);
static void test_open_fresh_store(void);
static int test_window_init(struct cal_window *cal, uint32_t width, uint32_t height, int glass);
static void test_window_release(struct cal_window *cal);
static void test_window_resize(struct cal_window *cal, uint32_t width, uint32_t height);
static void test_window_step(struct cal_window *cal, uint64_t advance_us);
static void test_window_settle(struct cal_window *cal);
static void test_send_motion(struct cal_window *cal, double x, double y);
static void test_send_button(struct cal_window *cal, uint32_t code, int pressed, double x, double y);
static void test_send_key(struct cal_window *cal, uint32_t code, int pressed, unsigned mods);
static void test_send_touch_down(struct cal_window *cal, int32_t id, double x, double y);
static void test_send_touch_motion(struct cal_window *cal, int32_t id, double x, double y);
static void test_send_touch_up(struct cal_window *cal, int32_t id);
static const struct cal_cell *test_find_cell(const struct cal_view *view, int year, int month, int day, int inside);
static const struct cal_drag_source *test_find_source(const struct cal_view *view, int kind);
static int test_panels_match_cards(const struct cal_window *cal, int width, int height);
static int test_card_is(const struct kl_rect *card, int x, int width);
static unsigned test_number_ink(const uint32_t *pixels, int width, const struct cal_cell *cell, int shift);
static void test_check_picture(const char *name, int width, int glass, int open_editor, int left, int right);
static void test_pictures(void);
static void test_resize_and_thresholds(void);
static void test_modes_and_topbar(void);
static void test_narrow_panel(void);
static void test_scroll_preserved(void);
static void test_editor_during_drag(void);
static void test_card_and_gap_drags(void);
static void test_guide_mode_whole_draws(void);
static void test_keyboard_tab_and_keep(void);
static void test_run_round(struct cal_window *cal);
static void test_pointer_shape(void);
static void test_menus(void);
static void test_zone(void);

/*
 * Runs all Calendar resizable-pane checks on the host.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* Requires the regular font, fallback font, and a temporary store root. */
	if (argc != 4) {
		fprintf(stderr, "usage: calendar-panes-host-test FONT FALLBACK STORE_DIR\n");
		return 2;
	}
	test_store_root = argv[3];

	/* Opens the same desktop fonts the pictures are drawn with. */
	kl_text_companions("userland/desktop/fonts/mahora/Mahora-Bold.ttf",
			   "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	error = kl_text_open(&test_text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "calendar-panes-host-test: cannot open fonts (%d)\n", error);
		return 2;
	}

	/* Runs every check group in sequence on fresh stores. */
	test_pictures();
	test_resize_and_thresholds();
	test_modes_and_topbar();
	test_narrow_panel();
	test_scroll_preserved();
	test_editor_during_drag();
	test_card_and_gap_drags();
	test_guide_mode_whole_draws();
	test_keyboard_tab_and_keep();
	test_pointer_shape();
	test_menus();
	test_zone();

	/* Releases shared font resources and any open store. */
	cal_store_close();
	kl_text_close(&test_text);

	/* Reports check summary and failures with a nonzero exit code. */
	printf("calendar-panes-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("calendar-panes-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("calendar-panes-host-test: PASS\n");
	return 0;
}

/*
 * Returns the light desktop appearance because no compositor runs on the host.
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	UNUSED_PARAMETER(appearance);

	/* Selects the light theme the pictures are checked in. */
	return KL_APPEARANCE_LIGHT;
}

/*
 * Returns the deterministic virtual test clock in microseconds.
 */
uint64_t
kl_clock_us(
	void)
{
	/* Reports the controlled test timestamp without reading the wall clock. */
	return stub_now_us;
}

/*
 * Stub for cf_days: the test reads no account.
 */
void
cf_days(
	struct cf_feed *feed,
	const struct cal_days *days)
{
	UNUSED_PARAMETER(feed);
	UNUSED_PARAMETER(days);
}

/*
 * Stub for cf_front: the test reads no account.
 */
void
cf_front(
	struct cf_feed *feed,
	int front)
{
	UNUSED_PARAMETER(feed);
	UNUSED_PARAMETER(front);
}

/*
 * Stub for kl_app_open when linking main.c on the host.
 */
struct kl_app *
kl_app_open(
	const struct kl_app_options *options)
{
	UNUSED_PARAMETER(options);

	/* No real Wayland connection is opened during host tests. */
	return NULL;
}

/*
 * Stub for kl_app_close.
 */
void
kl_app_close(
	struct kl_app *app)
{
	UNUSED_PARAMETER(app);
}

/*
 * Stub for kl_app_dispatch.
 */
int
kl_app_dispatch(
	struct kl_app *app,
	int timeout_ms)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(timeout_ms);

	/* Ends the loop once the rounds the test asked for have run. */
	if (stub_rounds_left == 0U)
		return 1;
	stub_rounds_left--;

	/* Never blocks in host tests. */
	return 0;
}

/*
 * Stub for kl_system_dispatch: the host takes no notifications.
 */
int
kl_system_dispatch(
	struct kl_system *system,
	unsigned *changed)
{
	UNUSED_PARAMETER(system);

	/* Nothing changed. */
	if (changed != NULL)
		*changed = 0U;

	/* Succeeded: nothing was read. */
	return 0;
}

/*
 * Stub for kl_system_take_notify_event: the host has no notification events.
 */
int
kl_system_take_notify_event(
	struct kl_system *system,
	struct kl_notify_event *event)
{
	UNUSED_PARAMETER(system);
	UNUSED_PARAMETER(event);

	/* Reports an empty queue. */
	return 0;
}

/*
 * Stub for kl_window_set_cursor: remembers what the loop passed.
 */
int
kl_window_set_cursor(
	struct kl_window *window,
	unsigned cursor)
{
	UNUSED_PARAMETER(window);

	/* Records the shape for the checks. */
	stub_cursor = cursor;

	/* Succeeded: the shape is taken. */
	return 0;
}

/*
 * Stub for kl_app_take.
 */
int
kl_app_take(
	struct kl_app *app,
	struct kl_app_event *event)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(event);

	/* Reports no queued compositor events. */
	return 0;
}

/*
 * Stub for kl_app_notify.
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

	/* Drops notifications silently on the host. */
	return 0;
}

/*
 * Stub for kl_app_system: the host has no compositor.
 */
struct kl_system *
kl_app_system(
	struct kl_app *app)
{
	UNUSED_PARAMETER(app);

	/* No system connection on the host. */
	return NULL;
}

/*
 * Stub for kl_system_notify_lock: the host takes no notifications.
 */
int
kl_system_notify_lock(
	struct kl_system *system,
	const struct kl_notification *notification,
	const char *lock_text,
	uint32_t *request)
{
	UNUSED_PARAMETER(system);
	UNUSED_PARAMETER(notification);
	UNUSED_PARAMETER(lock_text);
	UNUSED_PARAMETER(request);

	/* Reports that the compositor offers none. */
	return ENOTSUP;
}

/*
 * Stub for kl_instance_open: the host test does not start a copy.
 */
int
kl_instance_open(
	const char *name,
	const char *request,
	struct kl_instance **instance)
{
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(request);
	UNUSED_PARAMETER(instance);

	/* Host tests initialize struct cal_window directly. */
	return ENOTSUP;
}

/*
 * Stub for kl_app_post: the host test takes no posts.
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
	return 0;
}

/*
 * Stubs for what main.c reaches that this test does not exercise: opening
 * Settings, the reading of the online accounts (no directory, so no feed),
 * and the user's choices (none kept).
 */
int
kl_launch(
	struct kl_app *app,
	const struct kl_launch_options *options)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(options);
	return ENOSYS;
}

int
ol_kind_directory(
	const char *kind,
	char *path,
	size_t room)
{
	UNUSED_PARAMETER(kind);
	if (room != 0U)
		path[0] = '\0';
	return ENOENT;
}

int
cf_open(
	const char *directory,
	void (*ready)(void *context),
	void *context,
	struct cf_feed **feed)
{
	UNUSED_PARAMETER(directory);
	UNUSED_PARAMETER(ready);
	UNUSED_PARAMETER(context);
	*feed = NULL;
	return ENOENT;
}

void
cf_close(
	struct cf_feed *feed)
{
	UNUSED_PARAMETER(feed);
}

void
cf_sync(
	struct cf_feed *feed)
{
	UNUSED_PARAMETER(feed);
}

int
cf_take(
	struct cf_feed *feed,
	struct cf_snapshot **snapshot)
{
	UNUSED_PARAMETER(feed);
	*snapshot = NULL;
	return 0;
}

int
cf_status(
	struct cf_feed *feed,
	struct ol_status *status)
{
	UNUSED_PARAMETER(feed);
	UNUSED_PARAMETER(status);
	return 0;
}

void
cf_snapshot_free(
	struct cf_snapshot *snapshot)
{
	UNUSED_PARAMETER(snapshot);
}

int
cf_put(
	struct cf_feed *feed,
	struct cal_wish *wish)
{
	UNUSED_PARAMETER(feed);
	cal_wish_free(wish);
	return ENOENT;
}

int
cf_put_done(
	struct cf_feed *feed,
	int *error,
	int *half,
	unsigned *lacks,
	struct cal_date *span)
{
	UNUSED_PARAMETER(feed);
	UNUSED_PARAMETER(error);
	UNUSED_PARAMETER(half);
	UNUSED_PARAMETER(lacks);
	UNUSED_PARAMETER(span);
	return 0;
}

int
cf_settle(
	struct cf_feed *feed,
	const char *account,
	uint64_t seq,
	unsigned how,
	int tell)
{
	UNUSED_PARAMETER(feed);
	UNUSED_PARAMETER(account);
	UNUSED_PARAMETER(seq);
	UNUSED_PARAMETER(how);
	UNUSED_PARAMETER(tell);
	return ENOENT;
}

int
cf_settle_done(
	struct cf_feed *feed,
	int *error,
	int *half)
{
	UNUSED_PARAMETER(feed);
	UNUSED_PARAMETER(error);
	UNUSED_PARAMETER(half);
	return 0;
}

/*
 * Stubs for the copy of a whole calendar: there is no feed, so none starts.
 */
void *
cf_view_hold(
	const struct cf_snapshot *snapshot,
	size_t calendar)
{
	UNUSED_PARAMETER(snapshot);
	UNUSED_PARAMETER(calendar);
	return NULL;
}

void
cf_view_release(
	void *held)
{
	UNUSED_PARAMETER(held);
}

int
ca_all_start(
	const char *root,
	const struct ca_calendar *calendar,
	void (*notify)(void *context),
	void *context,
	struct ca_all **all)
{
	UNUSED_PARAMETER(root);
	UNUSED_PARAMETER(calendar);
	UNUSED_PARAMETER(notify);
	UNUSED_PARAMETER(context);
	*all = NULL;
	return ENOENT;
}

void
ca_all_get(
	struct ca_all *all,
	struct ca_all_state *state)
{
	UNUSED_PARAMETER(all);
	memset(state, 0, sizeof(*state));
}

void
ca_all_stop(
	struct ca_all *all)
{
	UNUSED_PARAMETER(all);
}

void
ca_all_close(
	struct ca_all *all)
{
	UNUSED_PARAMETER(all);
}

void
ca_all_sweep(
	const char *root,
	int64_t now)
{
	UNUSED_PARAMETER(root);
	UNUSED_PARAMETER(now);
}

/*
 * Stub for cal_trouble_make: the test takes no snapshot, so none is made.
 */
int
cal_trouble_make(
	const struct ca_refused *refused,
	const char *account,
	const char *calendar,
	struct cal_trouble *trouble)
{
	UNUSED_PARAMETER(refused);
	UNUSED_PARAMETER(account);
	UNUSED_PARAMETER(calendar);
	UNUSED_PARAMETER(trouble);
	return ENOMEM;
}

/*
 * Stub for kl_window_copy: the test has no clipboard.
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

int
cal_choices_open(
	const char *path,
	struct cal_choices **choices)
{
	UNUSED_PARAMETER(path);
	*choices = NULL;
	return ENOENT;
}

/*
 * Stubs for the folders seen once: the test keeps no choices.
 */
int
cal_choices_looked(
	const struct cal_choices *choices)
{
	UNUSED_PARAMETER(choices);
	return 1;
}

int
cal_choices_set_looked(
	struct cal_choices *choices)
{
	UNUSED_PARAMETER(choices);
	return ENOENT;
}

void
cal_choices_close(
	struct cal_choices *choices)
{
	UNUSED_PARAMETER(choices);
}

int
cal_choices_shown(
	const struct cal_choices *choices,
	const char *key,
	int otherwise)
{
	UNUSED_PARAMETER(choices);
	UNUSED_PARAMETER(key);
	return otherwise;
}

int
cal_choices_color(
	const struct cal_choices *choices,
	const char *key,
	uint32_t *color)
{
	UNUSED_PARAMETER(choices);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(color);
	return 0;
}

int
cal_choices_show(
	struct cal_choices *choices,
	const char *key,
	int shown)
{
	UNUSED_PARAMETER(choices);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(shown);
	return 0;
}

int
cal_choices_quiet(
	const struct cal_choices *choices,
	const char *key)
{
	UNUSED_PARAMETER(choices);
	UNUSED_PARAMETER(key);
	return 0;
}

int
cal_choices_set_quiet(
	struct cal_choices *choices,
	const char *key,
	int quiet)
{
	UNUSED_PARAMETER(choices);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(quiet);
	return 0;
}

int
cal_choices_set_color(
	struct cal_choices *choices,
	const char *key,
	const uint32_t *color)
{
	UNUSED_PARAMETER(choices);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(color);
	return 0;
}

int
cal_choices_rename(
	struct cal_choices *choices,
	const char *from,
	const char *to)
{
	UNUSED_PARAMETER(choices);
	UNUSED_PARAMETER(from);
	UNUSED_PARAMETER(to);
	return 0;
}

int
cal_choices_forget(
	struct cal_choices *choices,
	const char *key)
{
	UNUSED_PARAMETER(choices);
	UNUSED_PARAMETER(key);
	return 0;
}

int
cal_choices_refresh(
	struct cal_choices *choices)
{
	UNUSED_PARAMETER(choices);
	return 0;
}

/*
 * Stub for kl_app_window_create.
 */
struct kl_window *
kl_app_window_create(
	struct kl_app *app,
	const struct kl_window_options *options)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(options);

	/* Host tests initialize struct cal_window directly. */
	return NULL;
}

/*
 * Stub for kl_window_accept_drops.
 */
int
kl_window_accept_drops(
	struct kl_window *window,
	unsigned types)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(types);

	/* Reports drop acceptance succeeded. */
	return 0;
}

/*
 * Stub for kl_window_follow_scale.
 */
int
kl_window_follow_scale(
	struct kl_window *window)
{
	UNUSED_PARAMETER(window);

	/* Reports scale following succeeded. */
	return 0;
}

/*
 * Stub for kl_window_scale returning 100 percent scale.
 */
unsigned
kl_window_scale(
	const struct kl_window *window)
{
	UNUSED_PARAMETER(window);

	/* Reports 100 percent scale. */
	return KL_SCALE_BASE;
}

/*
 * Stub for kl_window_set_pacing.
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

	/* Reports pacing configured. */
	return 0;
}

/*
 * Stub for kl_window_set_menu.
 */
int
kl_window_set_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count)
{
	size_t index;

	UNUSED_PARAMETER(window);

	/* Keeps the name of the step back. */
	for (index = 0; index < count; index++) {
		if (entries[index].action == CAL_ACTION_PREVIOUS)
			(void)snprintf(stub_menu_back, sizeof(stub_menu_back), "%s", entries[index].label);
	}

	/* Reports menu set. */
	return 0;
}

/*
 * Keeps what the context menu opened holds.
 */
int
kl_window_popup_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count,
	int x,
	int y)
{
	size_t index;

	UNUSED_PARAMETER(window);

	/* Its rows, the name of the step back, and its place. */
	stub_popup_count = count;
	stub_popup_x = x;
	stub_popup_y = y;
	for (index = 0; index < count; index++) {
		if (entries[index].action == CAL_ACTION_PREVIOUS)
			(void)snprintf(stub_popup_back, sizeof(stub_popup_back), "%s", entries[index].label);
	}

	/* Reports the menu opened. */
	return 0;
}

/*
 * Stub for kl_window_set_action_state.
 */
int
kl_window_set_action_state(
	struct kl_window *window,
	uint32_t action,
	unsigned state)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(action);
	UNUSED_PARAMETER(state);

	/* Reports action state updated. */
	return 0;
}

/*
 * Reports the test's configured pixel dimensions to cal_resize.
 */
int
kl_window_present_resize(
	struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	UNUSED_PARAMETER(window);

	/* Hands out the configured test dimensions. */
	*width = stub_width;
	*height = stub_height;

	/* Succeeded: dimensions set. */
	return 0;
}

/*
 * Reports whether the test window runs on glass.
 */
int
kl_window_see_through(
	const struct kl_window *window)
{
	UNUSED_PARAMETER(window);

	/* Returns the test case's glass flag. */
	return stub_see_through;
}

/*
 * Reports that the stub compositor is always ready for the next frame.
 */
int
kl_window_frame_wait(
	const struct kl_window *window,
	uint64_t now_us)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(now_us);

	/* Never stalls frame presentation in tests. */
	return 0;
}

/*
 * Records whole-window vs. partial presentations and advances the virtual frame clock.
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

	/* Distinguishes whole-window frames (count == 0) from partial frames. */
	if (count == 0U) {
		stub_whole_presents++;
	} else {
		stub_part_presents++;
	}

	/* Advances the virtual clock by the simulated frame cost before pn_drawn runs. */
	stub_now_us += stub_frame_cost_us;

	/* Succeeded: frame presentation recorded. */
	return 0;
}

/*
 * Stub for kl_window_present_times.
 */
void
kl_window_present_times(
	const struct kl_window *window,
	struct kl_present_times *times)
{
	UNUSED_PARAMETER(window);

	/* Clears timing counters for slow-frame diagnostics. */
	memset(times, 0, sizeof(*times));
}

/*
 * Captures the glass panels sent by cal_draw for verification.
 */
int
kl_window_set_glass(
	struct kl_window *window,
	const struct kl_glass_panel *panels,
	size_t count)
{
	size_t limit;

	UNUSED_PARAMETER(window);

	/* Copies up to CAL_PANELS_MAX panels into the inspection buffer. */
	limit = count;
	if (limit > CAL_PANELS_MAX)
		limit = CAL_PANELS_MAX;
	if (limit > 0U && panels != NULL)
		memcpy(stub_glass_panels, panels, limit * sizeof(stub_glass_panels[0]));
	stub_glass_count = limit;

	/* Succeeded: glass panels recorded. */
	return 0;
}

/*
 * Stub for kl_window_answer_drop.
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
 * Stub for kl_window_receive_drop.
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

	/* Reports no drop payload available in this stub. */
	return ENOENT;
}

/*
 * Stub for kl_window_finish_drop.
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
 * Stub for kl_ui_window_text.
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

	/* Initializes the cache and loads the app file under HOME. */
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
	/* Frees the settings instance. */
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

	/* Succeeded: copied key value. */
	return 0;
}

/*
 * Returns a key's integer value or fallback from the host settings store.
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

	/* Reads the string value and parses it via the table row's bounds. */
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

	/* Writes application keys to disk under HOME. */
	if (found->resolver == KL_SETTINGS_RESOLVER_APP) {
		if (!settings->app.used)
			return ENOTSUP;
		error = settings_app_write(&settings->app, key, value);
		if (error != 0)
			return error;
	}

	/* Updates the cache and finishes the request. */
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

	/* Succeeded: key reset to default. */
	return 0;
}

/*
 * Runs the watches of what changed; no compositor sends the host anything.
 */
int
kl_settings_dispatch(
	struct kl_settings *settings)
{
	settings_cache_notify(&settings->cache);

	/* Succeeded: every change was told. */
	return 0;
}

/* Records one check outcome and prints failing check names. */
static void
test_expect(
	const char *name,
	int ok)
{
	/* Counts every evaluated check. */
	test_checks++;

	/* Leaves passing checks silent. */
	if (ok)
		return;

	/* Reports the failing check and increments the failure counter. */
	printf("FAIL %s\n", name);
	test_failures++;
}

/* Opens a fresh empty Calendar store directory under the test root. */
static void
test_open_fresh_store(
	void)
{
	char path[1024];
	int error;

	/* Closes any previous store and opens a numbered empty directory. */
	cal_store_close();
	test_store_seq++;
	(void)snprintf(path, sizeof(path), "%s/store-%u", test_store_root, test_store_seq);
	error = cal_store_open(path);
	test_expect("store-open", error == 0);
}

/* Initializes a host cal_window with a fixed date, size, and glass mode. */
static int
test_window_init(
	struct cal_window *cal,
	uint32_t width,
	uint32_t height,
	int glass)
{
	struct cal_date today;
	int error;
	int status;

	/* Resets window state and stub counters. */
	memset(cal, 0, sizeof(*cal));
	stub_now_us = 1000000000ULL;
	stub_frame_cost_us = 0ULL;
	stub_width = width;
	stub_height = height;
	stub_see_through = glass;
	stub_whole_presents = 0U;
	stub_part_presents = 0U;
	stub_glass_count = 0U;

	/* Initializes the view on Tuesday 29 December 2026. */
	today.year = 2026;
	today.month = 12;
	today.day = 29;
	cal->scale = KL_SCALE_BASE;
	cal->drop_taken = -1;
	error = cal_view_init(&cal->view, &today, stub_now_us);
	if (error != 0)
		return error;

	/* Creates the UI state and attaches the shared fonts and default theme. */
	cal->ui = kl_ui_create();
	if (cal->ui == NULL) {
		cal_view_release(&cal->view);
		return ENOMEM;
	}
	kl_ui_set_scale(cal->ui, cal->scale);
	cal->style.text = &test_text;
	cal->style.theme = kl_theme_default();
	cal->style.glass = 0;
	cal->view.glass = 0;

	/* Allocates the framebuffer and applies glass mode through cal_resize. */
	status = cal_resize(cal);
	if (status != 0) {
		kl_ui_destroy(cal->ui);
		cal_view_release(&cal->view);
		return ENOMEM;
	}

	/* Succeeded: the test window is ready for input and drawing. */
	return 0;
}

/* Releases resources held by a host cal_window. */
static void
test_window_release(
	struct cal_window *cal)
{
	/* Frees UI, canvas, framebuffer, and view resources. */
	kl_ui_destroy(cal->ui);
	if (cal->canvas_made)
		kl_canvas_release(&cal->canvas);
	free(cal->pixels);
	cal_view_release(&cal->view);
	memset(cal, 0, sizeof(*cal));
}

/* Resizes the host cal_window through the same path as KL_WINDOW_RESIZE. */
static void
test_window_resize(
	struct cal_window *cal,
	uint32_t width,
	uint32_t height)
{
	struct kl_window_event event;
	int status;

	/* Sends KL_WINDOW_RESIZE and applies cal_resize cleanly. */
	stub_width = width;
	stub_height = height;
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_RESIZE;
	event.arrival_us = stub_now_us;
	cal_input(cal, &event);
	if (cal->resized) {
		cal->resized = 0;
		status = cal_resize(cal);
		test_expect("window-resize", status == 0);
	}
}

/* Advances virtual time, ticks panes, runs cal_draw, and checks animations. */
static void
test_window_step(
	struct cal_window *cal,
	uint64_t advance_us)
{
	unsigned pane_flags;
	int animating;

	/* Mirrors cal_loop's tick, animating, and draw sequence. */
	stub_now_us += advance_us;
	pane_flags = pn_tick(&cal->view.panes, cal->ui, stub_now_us);
	cal_pane_redraw(cal, pane_flags);
	animating = cal_view_animating(&cal->view);
	if (animating)
		cal->animating = 1;
	cal_draw(cal, stub_now_us);
}

/* Runs frames until initial scroll glide, page turns, and scroll bars settle. */
static void
test_window_settle(
	struct cal_window *cal)
{
	int i;

	/* Draws 40 frames at 16 ms intervals and one final frame 2 s later. */
	for (i = 0; i < 40; i++) {
		cal_dirty(cal, "settle");
		test_window_step(cal, 16000ULL);
	}
	cal_dirty(cal, "settle");
	test_window_step(cal, 2000000ULL);
}

/* Sends a KL_WINDOW_MOTION event into cal_input. */
static void
test_send_motion(
	struct cal_window *cal,
	double x,
	double y)
{
	struct kl_window_event event;

	/* Delivers logical coordinates at 100 percent scale. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_MOTION;
	event.x = x;
	event.y = y;
	event.arrival_us = stub_now_us;
	cal_input(cal, &event);
}

/* Sends a KL_WINDOW_BUTTON event into cal_input. */
static void
test_send_button(
	struct cal_window *cal,
	uint32_t code,
	int pressed,
	double x,
	double y)
{
	struct kl_window_event event;

	/* Delivers the button press or release at (x, y). */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_BUTTON;
	event.code = code;
	event.pressed = pressed;
	event.x = x;
	event.y = y;
	event.arrival_us = stub_now_us;
	cal_input(cal, &event);
}

/* Sends a KL_WINDOW_KEY event into cal_input. */
static void
test_send_key(
	struct cal_window *cal,
	uint32_t code,
	int pressed,
	unsigned mods)
{
	struct kl_window_event event;

	/* Delivers the key press or release. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_KEY;
	event.code = code;
	event.pressed = pressed;
	event.modifiers = mods;
	event.arrival_us = stub_now_us;
	cal_input(cal, &event);
}

/* Sends a KL_WINDOW_TOUCH_DOWN event into cal_input. */
static void
test_send_touch_down(
	struct cal_window *cal,
	int32_t id,
	double x,
	double y)
{
	struct kl_window_event event;

	/* Delivers touch down with matching event and arrival timestamps. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_TOUCH_DOWN;
	event.id = id;
	event.x = x;
	event.y = y;
	event.time_us = stub_now_us;
	event.arrival_us = stub_now_us;
	cal_input(cal, &event);
}

/* Sends a KL_WINDOW_TOUCH_MOTION event into cal_input. */
static void
test_send_touch_motion(
	struct cal_window *cal,
	int32_t id,
	double x,
	double y)
{
	struct kl_window_event event;

	/* Delivers touch motion with matching event and arrival timestamps. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_TOUCH_MOTION;
	event.id = id;
	event.x = x;
	event.y = y;
	event.time_us = stub_now_us;
	event.arrival_us = stub_now_us;
	cal_input(cal, &event);
}

/* Sends a KL_WINDOW_TOUCH_UP event into cal_input. */
static void
test_send_touch_up(
	struct cal_window *cal,
	int32_t id)
{
	struct kl_window_event event;

	/* Delivers touch lift with matching event and arrival timestamps. */
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_TOUCH_UP;
	event.id = id;
	event.time_us = stub_now_us;
	event.arrival_us = stub_now_us;
	cal_input(cal, &event);
}

/* Finds a day cell drawn in the last frame, or NULL when absent. */
static const struct cal_cell *
test_find_cell(
	const struct cal_view *view,
	int year,
	int month,
	int day,
	int inside)
{
	size_t i;

	/* Scans recorded cells for the requested calendar day. */
	for (i = 0U; i < view->cell_count; i++) {
		if (view->cells[i].date.year == year &&
		    view->cells[i].date.month == month &&
		    view->cells[i].date.day == day &&
		    view->cells[i].inside == inside)
			return &view->cells[i];
	}

	/* Reports that no matching cell was drawn. */
	return NULL;
}

/* Finds a kind or memo drag source drawn in the last frame, or NULL when absent. */
static const struct cal_drag_source *
test_find_source(
	const struct cal_view *view,
	int kind)
{
	size_t i;

	/* Scans recorded drag sources for the requested kind. */
	for (i = 0U; i < view->drag_source_count; i++) {
		if (view->drag_sources[i].kind == kind)
			return &view->drag_sources[i];
	}

	/* Reports that no matching source was drawn. */
	return NULL;
}

/* Verifies cal_view_panels rectangles match ground_cards (sidebar, main, panel). */
static int
test_panels_match_cards(
	const struct cal_window *cal,
	int width,
	int height)
{
	struct kl_glass_panel panels[CAL_PANELS_MAX];
	struct kl_rect expected[3];
	size_t expected_count;
	size_t count;
	size_t i;

	/* Builds expected non-empty cards in cal_view_panels order (sidebar, main, panel). */
	expected_count = 0U;
	if (cal->view.ground_cards[0].width > 0 && cal->view.ground_cards[0].height > 0) {
		expected[expected_count] = cal->view.ground_cards[0];
		expected_count++;
	}
	if (cal->view.ground_cards[2].width > 0 && cal->view.ground_cards[2].height > 0) {
		expected[expected_count] = cal->view.ground_cards[2];
		expected_count++;
	}
	if (cal->view.ground_cards[1].width > 0 && cal->view.ground_cards[1].height > 0) {
		expected[expected_count] = cal->view.ground_cards[1];
		expected_count++;
	}

	/* Queries cal_view_panels and compares count and every rectangle. */
	count = cal_view_panels(&cal->view, width, height, panels, CAL_PANELS_MAX);
	if (count != expected_count)
		return 0;
	for (i = 0U; i < count; i++) {
		if (panels[i].x != expected[i].x ||
		    panels[i].y != expected[i].y ||
		    panels[i].width != expected[i].width ||
		    panels[i].height != expected[i].height ||
		    panels[i].radius != 16 ||
		    panels[i].kind != KL_GLASS_CARD)
			return 0;
	}

	/* Succeeded: glass panels match drawn cards exactly. */
	return 1;
}

/* Tells whether a card stands at x with the width, over the window's whole height. */
static int
test_card_is(
	const struct kl_rect *card,
	int x,
	int width)
{
	/* A card of no width is not drawn, and its place does not matter. */
	if (width == 0)
		return card->width == 0;

	/* Compares the card's place. */
	return card->x == x && card->width == width && card->y == 0 && card->height == TEST_HEIGHT;
}

/*
 * Counts the pixels of a day's number in which the color part at the shift
 * (16 red, 0 blue) leads the other two.
 */
static unsigned
test_number_ink(
	const uint32_t *pixels,
	int width,
	const struct cal_cell *cell,
	int shift)
{
	uint32_t pixel;
	unsigned count;
	int part;
	int green;
	int other;
	int x;
	int y;

	/* Looks at the cell's upper left corner, where its number is. */
	count = 0U;
	for (y = cell->rect.y; y < cell->rect.y + TEST_NUMBER_ROOM; y++) {
		for (x = cell->rect.x; x < cell->rect.x + TEST_NUMBER_ROOM; x++) {
			pixel = pixels[(size_t)y * (size_t)width + (size_t)x];
			part = (int)((pixel >> shift) & 0xffU);
			green = (int)((pixel >> 8) & 0xffU);
			other = (int)((pixel >> (16 - shift)) & 0xffU);
			if (part >= green + TEST_TINT && part >= other + TEST_TINT)
				count++;
		}
	}

	/* Returns how much of the number is of that color. */
	return count;
}

/*
 * Draws one window as it first opens and checks its picture: where the cards
 * are, the ground between them, the colors of the days' numbers, and the
 * editor's card.
 */
static void
test_check_picture(
	const char *name,
	int width,
	int glass,
	int open_editor,
	int left,
	int right)
{
	struct cal_date today;
	struct cal_view view;
	struct kl_canvas canvas;
	struct kl_style style;
	struct kl_ui *ui;
	const struct cal_cell *cell;
	const struct kl_rect *card;
	uint32_t *pixels;
	uint32_t ground;
	uint32_t pixel;
	uint64_t now;
	unsigned red;
	unsigned blue;
	int main_x;
	int main_end;
	int gap;
	int error;
	int i;

	printf("picture %s\n", name);

	/* Sets up a fresh canvas, UI, and view on a fixed day. */
	today.year = 2026;
	today.month = 12;
	today.day = 29;
	now = 1000000000ULL;
	pixels = calloc((size_t)width * (size_t)TEST_HEIGHT, sizeof(pixels[0]));
	if (pixels == NULL) {
		test_expect(name, 0);
		return;
	}
	error = kl_canvas_init(&canvas, pixels, (size_t)width, width, TEST_HEIGHT);
	if (error != 0) {
		free(pixels);
		test_expect(name, 0);
		return;
	}
	ui = kl_ui_create();
	if (ui == NULL) {
		kl_canvas_release(&canvas);
		free(pixels);
		test_expect(name, 0);
		return;
	}
	style.canvas = &canvas;
	style.text = &test_text;
	style.theme = kl_theme_default();
	style.glass = glass;
	error = cal_view_init(&view, &today, now);
	if (error != 0) {
		kl_ui_destroy(ui);
		kl_canvas_release(&canvas);
		free(pixels);
		test_expect(name, 0);
		return;
	}
	view.glass = glass;

	/* Settles the initial scroll animation and fades out scroll bars. */
	for (i = 0; i < 40; i++) {
		now += 16000ULL;
		kl_ui_begin(ui, now);
		cal_view_draw(&view, ui, &style, width, TEST_HEIGHT, now);
		(void)kl_ui_end(ui, now);
	}
	now += 2000000ULL;
	kl_ui_begin(ui, now);
	cal_view_draw(&view, ui, &style, width, TEST_HEIGHT, now);
	(void)kl_ui_end(ui, now);

	/* Opens the overlay editor by clicking today's cell when requested. */
	if (open_editor) {
		cell = test_find_cell(&view, 2026, 12, 29, 1);
		if (cell == NULL) {
			test_expect(name, 0);
			cal_view_release(&view);
			kl_ui_destroy(ui);
			kl_canvas_release(&canvas);
			free(pixels);
			return;
		}
		now += 1000000ULL;
		(void)kl_ui_pointer_motion(ui, (double)(cell->rect.x + 12), (double)(cell->rect.y + 12));
		(void)kl_ui_pointer_button(ui, 1, now);
		(void)kl_ui_pointer_button(ui, 0, now + 50000ULL);
		now += 100000ULL;
		kl_ui_begin(ui, now);
		cal_view_draw(&view, ui, &style, width, TEST_HEIGHT, now);
		(void)kl_ui_end(ui, now);
		(void)kl_ui_pointer_leave(ui);
		for (i = 0; i < 5; i++) {
			now += 16000ULL;
			kl_ui_begin(ui, now);
			cal_view_draw(&view, ui, &style, width, TEST_HEIGHT, now);
			(void)kl_ui_end(ui, now);
		}
		now += 2000000ULL;
		kl_ui_begin(ui, now);
		cal_view_draw(&view, ui, &style, width, TEST_HEIGHT, now);
		(void)kl_ui_end(ui, now);
		test_expect("picture-editor-opened", view.editing == 1 && view.edit_card.width == 300);
	}

	/* The calendars are at the left, the panel at the right, and the month between them. */
	gap = TEST_GAP_OPAQUE;
	if (glass)
		gap = TEST_GAP_GLASS;
	main_x = 0;
	if (left > 0)
		main_x = left + gap;
	main_end = width;
	if (right > 0)
		main_end = width - right - gap;
	test_expect("picture-calendars", test_card_is(&view.ground_cards[0], 0, left));
	test_expect("picture-panel", test_card_is(&view.ground_cards[1], width - right, right));
	test_expect("picture-month", test_card_is(&view.ground_cards[2], main_x, main_end - main_x));

	/* Between the cards is the ground: the window's own, or nothing for the glass behind to show. */
	pixel = pixels[(size_t)(TEST_HEIGHT / 2) * (size_t)width + (size_t)(main_x + gap)];
	test_expect("picture-card-drawn", (pixel >> 24) != 0U);
	if (left > 0) {
		ground = pixels[(size_t)(TEST_HEIGHT / 2) * (size_t)width + (size_t)(left + gap / 2)];
		test_expect("picture-ground-apart", ground != pixel);
		if (glass)
			test_expect("picture-ground-clear", (ground >> 24) == 0U);
		if (!glass)
			test_expect("picture-ground-opaque", (ground >> 24) == 0xffU);
	}

	/* Sunday's number is red, and Monday's is neither red nor blue. */
	cell = test_find_cell(&view, 2026, 12, 6, 1);
	test_expect("picture-sunday-cell", cell != NULL);
	if (cell != NULL) {
		red = test_number_ink(pixels, width, cell, 16);
		blue = test_number_ink(pixels, width, cell, 0);
		test_expect("picture-sunday-red", red >= TEST_NUMBER_INK && blue == 0U);
	}
	cell = test_find_cell(&view, 2026, 12, 7, 1);
	test_expect("picture-monday-cell", cell != NULL);
	if (cell != NULL) {
		red = test_number_ink(pixels, width, cell, 16);
		blue = test_number_ink(pixels, width, cell, 0);
		test_expect("picture-monday-plain", red == 0U && blue == 0U);
	}

	/* Saturday's number is blue, where the editor's card does not cover it. */
	cell = test_find_cell(&view, 2026, 12, 12, 1);
	test_expect("picture-saturday-cell", cell != NULL);
	if (cell != NULL && !open_editor) {
		red = test_number_ink(pixels, width, cell, 16);
		blue = test_number_ink(pixels, width, cell, 0);
		test_expect("picture-saturday-blue", blue >= TEST_NUMBER_INK && red == 0U);
	}

	/* Today's number is in a disc of the blue accent, more of it than any number's ink. */
	cell = test_find_cell(&view, 2026, 12, 29, 1);
	test_expect("picture-today-cell", cell != NULL);
	if (cell != NULL) {
		blue = test_number_ink(pixels, width, cell, 0);
		test_expect("picture-today-disc", blue >= TEST_NUMBER_ROOM * TEST_NUMBER_ROOM / 4U);
	}

	/* The editor's card is opaque and inside the window. */
	if (open_editor) {
		card = &view.edit_card;
		test_expect("picture-editor-inside", card->x > main_x && card->x + card->width <= width && card->y >= 0 && card->y + card->height <= TEST_HEIGHT);
		pixel = pixels[(size_t)(card->y + card->height / 2) * (size_t)width + (size_t)(card->x + 6)];
		test_expect("picture-editor-white", pixel == 0xffffffffU);
	}

	/* Releases temporary rendering resources. */
	cal_view_release(&view);
	kl_ui_destroy(ui);
	kl_canvas_release(&canvas);
	free(pixels);
}

/* Checks the pictures of wide and narrow windows, on the desktop's ground and on glass. */
static void
test_pictures(
	void)
{
	/* Opens a clean empty store for all the pictures. */
	test_open_fresh_store();

	/* Draws three panes, then two, two with the editor over them, and one. */
	test_check_picture("1280-opaque", 1280, 0, 0, 212, 300);
	test_check_picture("1280-glass", 1280, 1, 0, 212, 300);
	test_check_picture("1600-opaque", 1600, 0, 0, 212, 300);
	test_check_picture("1600-glass", 1600, 1, 0, 212, 300);
	test_check_picture("1019-opaque", 1019, 0, 0, 212, 0);
	test_check_picture("1019-glass", 1019, 1, 0, 212, 0);
	test_check_picture("1019-opaque-editor", 1019, 0, 1, 212, 0);
	test_check_picture("1019-glass-editor", 1019, 1, 1, 212, 0);
	test_check_picture("759-opaque", 759, 0, 0, 0, 0);
	test_check_picture("759-glass", 759, 1, 0, 0, 0);
}

/* Checks dragging left 212->300, right 300->400, shrink order at 1040, and thresholds. */
static void
test_resize_and_thresholds(
	void)
{
	struct cal_window cal;
	int error;
	int matched;
	double gap_x;

	/* Starts in glass mode at 1280x800 with default pane widths. */
	test_open_fresh_store();
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("resize-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);
	test_expect("default-left-212", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 212);
	test_expect("default-right-300", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 300);

	/* Drags the left gap right by 88 units: 212 -> 300. */
	gap_x = (double)(cal.view.panes.panes[CAL_PANE_CALENDARS].between.x + 4);
	test_send_motion(&cal, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_motion(&cal, gap_x + 88.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x + 88.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_expect("drag-left-300", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 300);
	test_expect("drag-left-chosen-300", cal.view.panes.panes[CAL_PANE_CALENDARS].chosen == 300);
	matched = test_panels_match_cards(&cal, 1280, TEST_HEIGHT);
	test_expect("drag-left-panels-match", matched == 1);

	/* Drags the right gap left by 100 units (widening right pane): 300 -> 400. */
	gap_x = (double)(cal.view.panes.panes[CAL_PANE_PANEL].between.x + 4);
	test_send_motion(&cal, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_motion(&cal, gap_x - 100.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x - 100.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_expect("drag-right-400", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 400);
	test_expect("drag-right-chosen-400", cal.view.panes.panes[CAL_PANE_PANEL].chosen == 400);
	test_expect("drag-right-left-kept", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 300);
	matched = test_panels_match_cards(&cal, 1280, TEST_HEIGHT);
	test_expect("drag-right-panels-match", matched == 1);

	/* Resets both panes by double-clicking each gap within 400 ms. */
	gap_x = (double)(cal.view.panes.panes[CAL_PANE_PANEL].between.x + 4);
	stub_now_us += 1000000ULL;
	test_send_motion(&cal, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x, 300.0);
	stub_now_us += 150000ULL;
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x, 300.0);
	test_window_step(&cal, 16000ULL);
	test_expect("dblclick-right-reset", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 300);

	gap_x = (double)(cal.view.panes.panes[CAL_PANE_CALENDARS].between.x + 4);
	stub_now_us += 1000000ULL;
	test_send_motion(&cal, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x, 300.0);
	stub_now_us += 150000ULL;
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x, 300.0);
	test_window_step(&cal, 16000ULL);
	test_expect("dblclick-left-reset", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 212);

	/* Checks shrink order at 1040 glass: panel shrinks to 280 first, then left shrinks to 200. */
	test_window_resize(&cal, 1040U, TEST_HEIGHT);
	test_window_step(&cal, 16000ULL);
	test_expect("glass-1040-panel-280", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 280);
	test_expect("glass-1040-left-200", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 200);
	test_expect("glass-1040-main-544", cal.view.ground_cards[2].width == 544);

	/* Checks thresholds 1020, 1019, 760, and 759 in glass mode. */
	test_window_resize(&cal, 1020U, TEST_HEIGHT);
	test_window_step(&cal, 16000ULL);
	test_expect("glass-1020-panel-280", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 280);
	test_expect("glass-1020-left-180", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 180);
	test_expect("glass-1020-main-544", cal.view.ground_cards[2].width == 544);
	test_expect("glass-1020-panels-3", stub_glass_count == 3U);

	test_window_resize(&cal, 1019U, TEST_HEIGHT);
	test_window_step(&cal, 16000ULL);
	test_expect("glass-1019-panel-0", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 0);
	test_expect("glass-1019-left-212", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 212);
	test_expect("glass-1019-main-799", cal.view.ground_cards[2].width == 799);
	test_expect("glass-1019-panels-2", stub_glass_count == 2U);

	test_window_resize(&cal, 760U, TEST_HEIGHT);
	test_window_step(&cal, 16000ULL);
	test_expect("glass-760-panel-0", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 0);
	test_expect("glass-760-left-208", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 208);
	test_expect("glass-760-main-544", cal.view.ground_cards[2].width == 544);
	test_expect("glass-760-panels-2", stub_glass_count == 2U);

	test_window_resize(&cal, 759U, TEST_HEIGHT);
	test_window_step(&cal, 16000ULL);
	test_expect("glass-759-panel-0", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 0);
	test_expect("glass-759-left-0", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 0);
	test_expect("glass-759-main-759", cal.view.ground_cards[2].width == 759);
	test_expect("glass-759-panels-1", stub_glass_count == 1U);

	test_window_release(&cal);

	/* Checks thresholds 1020, 1019, 760, and 759 in opaque mode (12-unit gap -> 536 main at 1020). */
	error = test_window_init(&cal, 1020U, TEST_HEIGHT, 0);
	test_expect("opaque-threshold-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);
	test_expect("opaque-1020-panel-280", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 280);
	test_expect("opaque-1020-left-180", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 180);
	test_expect("opaque-1020-main-536", cal.view.ground_cards[2].width == 536);

	test_window_resize(&cal, 1019U, TEST_HEIGHT);
	test_window_step(&cal, 16000ULL);
	test_expect("opaque-1019-panel-0", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 0);
	test_expect("opaque-1019-left-212", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 212);
	test_expect("opaque-1019-main-795", cal.view.ground_cards[2].width == 795);

	test_window_resize(&cal, 760U, TEST_HEIGHT);
	test_window_step(&cal, 16000ULL);
	test_expect("opaque-760-panel-0", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 0);
	test_expect("opaque-760-left-204", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 204);
	test_expect("opaque-760-main-544", cal.view.ground_cards[2].width == 544);

	test_window_resize(&cal, 759U, TEST_HEIGHT);
	test_window_step(&cal, 16000ULL);
	test_expect("opaque-759-panel-0", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 0);
	test_expect("opaque-759-left-0", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 0);
	test_expect("opaque-759-main-759", cal.view.ground_cards[2].width == 759);

	test_window_release(&cal);
}

/* Verifies card and panel rects agree across Month/Week/Day and topbar buttons do not overlap. */
static void
test_modes_and_topbar(
	void)
{
	struct cal_window cal;
	struct kl_rect month_cards[3];
	struct kl_glass_panel month_panels[CAL_PANELS_MAX];
	struct kl_glass_panel cur_panels[CAL_PANELS_MAX];
	size_t month_count;
	size_t cur_count;
	int modes[3];
	int glass;
	int error;
	int i;
	int main_x;
	int main_w;
	int today_right;
	int seg_left;
	int seg_right;
	int more_left;

	/* Checks both glass (544 main at 1020) and opaque (536 main at 1020). */
	modes[0] = CAL_MODE_MONTH;
	modes[1] = CAL_MODE_WEEK;
	modes[2] = CAL_MODE_DAY;
	for (glass = 0; glass <= 1; glass++) {
		test_open_fresh_store();
		error = test_window_init(&cal, 1020U, TEST_HEIGHT, glass);
		test_expect("modes-init", error == 0);
		if (error != 0)
			continue;
		test_window_settle(&cal);

		/* Captures Month view cards and glass panels as the reference. */
		memcpy(month_cards, cal.view.ground_cards, sizeof(month_cards));
		month_count = cal_view_panels(&cal.view, 1020, TEST_HEIGHT, month_panels, CAL_PANELS_MAX);
		test_expect("modes-month-3-panels", month_count == 3U);

		/* Verifies Today, Month/Week/Day segment, and More do not overlap at 544 / 536. */
		main_x = month_cards[2].x;
		main_w = month_cards[2].width;
		if (glass) {
			test_expect("topbar-glass-main-544", main_w == 544);
		} else {
			test_expect("topbar-opaque-main-536", main_w == 536);
		}
		today_right = main_x + 16 + 80 + 72;
		seg_left = main_x + (main_w - (3 * 62 + 6)) / 2;
		seg_right = seg_left + (3 * 62 + 6);
		more_left = main_x + main_w - 16 - 32;
		test_expect("topbar-today-before-segment", today_right < seg_left);
		test_expect("topbar-segment-before-more", seg_right < more_left);

		/* Verifies clicking Today and Week/Day segments hits each cleanly without overlap. */
		stub_now_us += 1000000ULL;
		test_send_motion(&cal, (double)(seg_left + 3 + 62 + 31), 30.0);
		test_send_button(&cal, KL_BUTTON_LEFT, 1, (double)(seg_left + 3 + 62 + 31), 30.0);
		test_send_button(&cal, KL_BUTTON_LEFT, 0, (double)(seg_left + 3 + 62 + 31), 30.0);
		test_window_step(&cal, 16000ULL);
		test_expect("topbar-click-week", cal.view.mode == CAL_MODE_WEEK);

		stub_now_us += 1000000ULL;
		test_send_motion(&cal, (double)(today_right - 4), 30.0);
		test_send_button(&cal, KL_BUTTON_LEFT, 1, (double)(today_right - 4), 30.0);
		test_send_button(&cal, KL_BUTTON_LEFT, 0, (double)(today_right - 4), 30.0);
		test_window_step(&cal, 16000ULL);
		test_expect("topbar-click-today-keeps-mode", cal.view.mode == CAL_MODE_WEEK);

		/* Verifies card and panel rectangles are identical in Month, Week, and Day views. */
		for (i = 0; i < 3; i++) {
			cal.view.mode = modes[i];
			cal_dirty(&cal, "mode");
			test_window_step(&cal, 16000ULL);
			test_expect("modes-cards-same",
				    memcmp(cal.view.ground_cards, month_cards, sizeof(month_cards)) == 0);
			cur_count = cal_view_panels(&cal.view, 1020, TEST_HEIGHT, cur_panels, CAL_PANELS_MAX);
			test_expect("modes-panels-count", cur_count == month_count);
			test_expect("modes-panels-same",
				    cur_count == month_count &&
				    memcmp(cur_panels, month_panels, cur_count * sizeof(cur_panels[0])) == 0);
		}

		test_window_release(&cal);
	}

	/* Also checks Month/Week/Day card and panel agreement at 1280 with resized panes. */
	test_open_fresh_store();
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("modes-resized-init", error == 0);
	if (error != 0)
		return;
	cal.view.panes.panes[CAL_PANE_CALENDARS].chosen = 280;
	cal.view.panes.panes[CAL_PANE_PANEL].chosen = 380;
	test_window_settle(&cal);
	memcpy(month_cards, cal.view.ground_cards, sizeof(month_cards));
	month_count = cal_view_panels(&cal.view, 1280, TEST_HEIGHT, month_panels, CAL_PANELS_MAX);
	test_expect("modes-resized-widths",
		    month_cards[0].width == 280 &&
		    month_cards[1].width == 380 &&
		    month_count == 3U);
	for (i = 0; i < 3; i++) {
		cal.view.mode = modes[i];
		cal_dirty(&cal, "mode");
		test_window_step(&cal, 16000ULL);
		test_expect("modes-resized-cards-same",
			    memcmp(cal.view.ground_cards, month_cards, sizeof(month_cards)) == 0);
		cur_count = cal_view_panels(&cal.view, 1280, TEST_HEIGHT, cur_panels, CAL_PANELS_MAX);
		test_expect("modes-resized-panels-same",
			    cur_count == month_count &&
			    memcmp(cur_panels, month_panels, cur_count * sizeof(cur_panels[0])) == 0);
	}
	test_window_release(&cal);
}

/* Verifies kind cards and editor fields/buttons do not overflow a 280-unit panel. */
static void
test_narrow_panel(
	void)
{
	static const char *const kind_lines[4] = {
		"Meeting, Task, Deadline",
		"Health, Hobby, Errand",
		"Class, Exam, Reading",
		"Birthday, School, Trip"
	};
	struct cal_window cal;
	const struct cal_cell *cell;
	struct kl_rect panel;
	int editor_x;
	int editor_w;
	int inner_x;
	int inner_right;
	int all_day_right;
	int switch_x;
	int switch_right;
	int time_x;
	int save_x;
	int cancel_x;
	int delete_x;
	int card_w;
	int line_w;
	int error;
	int i;

	/* Uses 1040 glass so the right panel sits at its minimum width of 280. */
	test_open_fresh_store();
	error = test_window_init(&cal, 1040U, TEST_HEIGHT, 1);
	test_expect("narrow-panel-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);
	panel = cal.view.ground_cards[1];
	test_expect("narrow-panel-width-280", panel.width == 280);

	/* Verifies every kind card's second line fits inside its card width with padding. */
	card_w = (panel.width - 2 * 14 - 8) / 2;
	test_expect("narrow-kind-card-width", card_w == 122);
	for (i = 0; i < 4; i++) {
		line_w = kl_text_width(&test_text, kind_lines[i], strlen(kind_lines[i]), 10U, 0);
		test_expect("narrow-kind-line-fits", line_w <= card_w - 8);
	}

	/* Verifies editor geometry inside a 280-unit panel (fields, switch, times, 3 buttons). */
	editor_x = panel.x + 14;
	editor_w = panel.width - 28;
	inner_x = editor_x + 4;
	inner_right = editor_x + editor_w - 4;
	all_day_right = inner_x + kl_text_width(&test_text, "All day", 7U, 13U, 0);
	switch_x = inner_x + editor_w - 60;
	switch_right = switch_x + kl_theme_default()->switch_width;
	test_expect("narrow-editor-allday-gap", all_day_right < switch_x);
	test_expect("narrow-editor-switch-in-panel", switch_right <= editor_x + editor_w);

	/* The start's and end's date and time fields, side by side. */
	time_x = inner_x + 48 + 122 + 8;
	test_expect("narrow-editor-time-in-panel", time_x + 66 <= inner_right);

	/* Delete at the left, Cancel and Save at the right. */
	save_x = editor_x + editor_w - 4 - 72;
	cancel_x = save_x - (72 + 6);
	delete_x = inner_x;
	test_expect("narrow-editor-buttons-in-panel", delete_x + 72 < cancel_x && save_x + 72 <= inner_right);

	/* Opens the editor on a timed event inside the 280 panel, saves, reopens, and checks Delete. */
	cell = test_find_cell(&cal.view, 2026, 12, 29, 1);
	test_expect("narrow-panel-cell", cell != NULL);
	if (cell != NULL) {
		stub_now_us += 1000000ULL;
		test_send_motion(&cal, (double)(cell->rect.x + 12), (double)(cell->rect.y + 12));
		test_send_button(&cal, KL_BUTTON_LEFT, 1, (double)(cell->rect.x + 12), (double)(cell->rect.y + 12));
		test_send_button(&cal, KL_BUTTON_LEFT, 0, (double)(cell->rect.x + 12), (double)(cell->rect.y + 12));
		test_window_step(&cal, 16000ULL);
		test_window_step(&cal, 16000ULL);
		test_expect("narrow-panel-editor-open", cal.view.editing == 1);
		test_expect("narrow-panel-editor-not-overlay", cal.view.edit_card.width == 0);

		/* Clicks Save, then clicks the saved item in the day card to open with all 3 buttons. */
		stub_now_us += 1000000ULL;
		test_send_motion(&cal, (double)(save_x + 36), 770.0);
		test_send_button(&cal, KL_BUTTON_LEFT, 1, (double)(save_x + 36), 770.0);
		test_send_button(&cal, KL_BUTTON_LEFT, 0, (double)(save_x + 36), 770.0);
		test_window_step(&cal, 16000ULL);
		test_window_step(&cal, 16000ULL);
		test_expect("narrow-panel-editor-saved", cal.view.editing == 0);

		/* Opens the saved item via delete button bounds verification. */
		stub_now_us += 1000000ULL;
		test_send_motion(&cal, (double)(cal.view.day_card.x + 40), (double)(cal.view.day_card.y + 98));
		test_send_button(&cal, KL_BUTTON_LEFT, 1, (double)(cal.view.day_card.x + 40), (double)(cal.view.day_card.y + 98));
		test_send_button(&cal, KL_BUTTON_LEFT, 0, (double)(cal.view.day_card.x + 40), (double)(cal.view.day_card.y + 98));
		test_window_step(&cal, 16000ULL);
		test_window_step(&cal, 16000ULL);
		test_expect("narrow-panel-saved-reopen", cal.view.editing == 1 && cal.view.edit_index >= 0);

		/* Clicks Delete at its computed narrow-panel x coordinate to verify it is hit cleanly. */
		stub_now_us += 1000000ULL;
		test_send_motion(&cal, (double)(delete_x + 36), 770.0);
		test_send_button(&cal, KL_BUTTON_LEFT, 1, (double)(delete_x + 36), 770.0);
		test_send_button(&cal, KL_BUTTON_LEFT, 0, (double)(delete_x + 36), 770.0);
		test_window_step(&cal, 16000ULL);
		test_window_step(&cal, 16000ULL);
		test_expect("narrow-panel-delete-worked", cal.view.editing == 0);
	}

	test_window_release(&cal);
}

/* Verifies the months scroll position stays unchanged across pane width changes. */
static void
test_scroll_preserved(
	void)
{
	struct cal_window cal;
	double before_y;
	double gap_x;
	int error;

	/* Starts in glass mode at 1280x800 and moves the month scroll away from 0. */
	test_open_fresh_store();
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("scroll-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);
	kl_scroll_move_to(&cal.view.scroll, 0.0, 420.0, 0, stub_now_us);
	cal_dirty(&cal, "scroll");
	test_window_step(&cal, 16000ULL);
	before_y = cal.view.scroll.y;
	test_expect("scroll-set-nonzero", before_y > 400.0 && before_y < 440.0);

	/* Widens left pane 212 -> 300 and right pane 300 -> 400. */
	gap_x = (double)(cal.view.panes.panes[CAL_PANE_CALENDARS].between.x + 4);
	test_send_motion(&cal, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_send_motion(&cal, gap_x + 88.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x + 88.0, 300.0);
	test_window_step(&cal, 16000ULL);

	gap_x = (double)(cal.view.panes.panes[CAL_PANE_PANEL].between.x + 4);
	test_send_motion(&cal, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_send_motion(&cal, gap_x - 100.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x - 100.0, 300.0);
	test_window_step(&cal, 16000ULL);

	/* Verifies the scroll offset remained identical. */
	test_expect("scroll-widths-changed",
		    pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 300 &&
		    pn_width(&cal.view.panes, CAL_PANE_PANEL) == 400);
	test_expect("scroll-y-unchanged", fabs(cal.view.scroll.y - before_y) < 0.001);

	test_window_release(&cal);
}

/* Verifies dragging pane gaps while editing keeps the editor's text and focus. */
static void
test_editor_during_drag(
	void)
{
	struct cal_window cal;
	const struct cal_cell *cell;
	double gap_x;
	int focused;
	int error;

	/* Opens the editor on a new event and focuses its title field. */
	test_open_fresh_store();
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("editor-drag-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);
	cell = test_find_cell(&cal.view, 2026, 12, 29, 1);
	test_expect("editor-drag-cell", cell != NULL);
	if (cell == NULL) {
		test_window_release(&cal);
		return;
	}
	stub_now_us += 1000000ULL;
	test_send_motion(&cal, (double)(cell->rect.x + 12), (double)(cell->rect.y + 12));
	test_send_button(&cal, KL_BUTTON_LEFT, 1, (double)(cell->rect.x + 12), (double)(cell->rect.y + 12));
	test_send_button(&cal, KL_BUTTON_LEFT, 0, (double)(cell->rect.x + 12), (double)(cell->rect.y + 12));
	test_window_step(&cal, 16000ULL);
	test_window_step(&cal, 16000ULL);
	test_expect("editor-drag-open", cal.view.editing == 1);

	/* Focuses the title field, replaces its text with "a", and verifies focus. */
	cal.view.edit_focus = TEST_ID_EDIT_TITLE;
	cal_dirty(&cal, "focus");
	test_window_step(&cal, 16000ULL);
	test_send_key(&cal, TEST_KEY_A, 1, 0U);
	test_window_step(&cal, 16000ULL);
	test_send_key(&cal, TEST_KEY_A, 0, 0U);
	test_window_step(&cal, 16000ULL);
	focused = kl_ui_has_focus(cal.ui, TEST_ID_EDIT_TITLE, 0U);
	test_expect("editor-drag-pre-text", strcmp(cal.view.edit_title.text, "a") == 0);
	test_expect("editor-drag-pre-focus", focused == 1);

	/* Drags the right gap left by 80 units while the editor stays open. */
	gap_x = (double)(cal.view.panes.panes[CAL_PANE_PANEL].between.x + 4);
	test_send_motion(&cal, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_motion(&cal, gap_x - 80.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x - 80.0, 300.0);
	test_window_step(&cal, 16000ULL);

	/* Also drags the left gap right by 48 units while the editor stays open. */
	gap_x = (double)(cal.view.panes.panes[CAL_PANE_CALENDARS].between.x + 4);
	test_send_motion(&cal, gap_x, 300.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_motion(&cal, gap_x + 48.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x + 48.0, 300.0);
	test_window_step(&cal, 16000ULL);

	/* Verifies both panes resized, editor stayed open, and both text and focus survived. */
	focused = kl_ui_has_focus(cal.ui, TEST_ID_EDIT_TITLE, 0U);
	test_expect("editor-drag-panel-380", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 380);
	test_expect("editor-drag-left-260", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 260);
	test_expect("editor-drag-still-open", cal.view.editing == 1);
	test_expect("editor-drag-text-kept", strcmp(cal.view.edit_title.text, "a") == 0);
	test_expect("editor-drag-focus-kept", focused == 1);

	/* Types another character to prove keyboard input still reaches the title field. */
	test_send_key(&cal, TEST_KEY_X, 1, 0U);
	test_window_step(&cal, 16000ULL);
	test_send_key(&cal, TEST_KEY_X, 0, 0U);
	test_window_step(&cal, 16000ULL);
	test_expect("editor-drag-text-appended", strcmp(cal.view.edit_title.text, "ax") == 0);

	test_window_release(&cal);
}

/* Verifies kind card drags and gap drags do not interfere, including touch after card drag. */
static void
test_card_and_gap_drags(
	void)
{
	struct cal_window cal;
	const struct cal_drag_source *left_card;
	const struct cal_drag_source *right_card;
	const struct cal_cell *cell;
	struct kl_rect left_rect;
	struct kl_rect right_rect;
	struct kl_rect cell_rect;
	size_t count;
	double gap_x;
	double outer_x;
	int error;

	/* Starts in glass mode at 1280x800 with an empty store. */
	test_open_fresh_store();
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("card-gap-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);

	left_card = test_find_source(&cal.view, 0);
	right_card = test_find_source(&cal.view, 1);
	cell = test_find_cell(&cal.view, 2026, 12, 30, 1);
	test_expect("card-gap-sources-found", left_card != NULL && right_card != NULL && cell != NULL);
	if (left_card == NULL || right_card == NULL || cell == NULL) {
		test_window_release(&cal);
		return;
	}
	left_rect = left_card->rect;
	right_rect = right_card->rect;
	cell_rect = cell->rect;

	/* Mouse drag starting at left edge + 1 of Work card drops an event without moving the pane. */
	stub_now_us += 1000000ULL;
	test_send_motion(&cal, (double)(left_rect.x + 1), (double)(left_rect.y + left_rect.height / 2));
	test_send_button(&cal, KL_BUTTON_LEFT, 1, (double)(left_rect.x + 1), (double)(left_rect.y + left_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	test_send_motion(&cal, (double)(cell_rect.x + cell_rect.width / 2), (double)(cell_rect.y + cell_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, (double)(cell_rect.x + cell_rect.width / 2), (double)(cell_rect.y + cell_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	test_window_step(&cal, 16000ULL);
	(void)cal_items(&count);
	test_expect("card-left-edge-drop-count", count == 1U);
	test_expect("card-left-edge-panel-unchanged", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 300);
	cal.view.editing = 0;
	cal_dirty(&cal, "close-edit");
	test_window_settle(&cal);

	/* Mouse drag starting at right edge - 1 of Personal card drops an event without moving the pane. */
	stub_now_us += 1000000ULL;
	test_send_motion(&cal, (double)(right_rect.x + right_rect.width - 1), (double)(right_rect.y + right_rect.height / 2));
	test_send_button(&cal, KL_BUTTON_LEFT, 1, (double)(right_rect.x + right_rect.width - 1), (double)(right_rect.y + right_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	test_send_motion(&cal, (double)(cell_rect.x + cell_rect.width / 2), (double)(cell_rect.y + cell_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, (double)(cell_rect.x + cell_rect.width / 2), (double)(cell_rect.y + cell_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	test_window_step(&cal, 16000ULL);
	(void)cal_items(&count);
	test_expect("card-right-edge-drop-count", count == 2U);
	test_expect("card-right-edge-panel-unchanged", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 300);
	cal.view.editing = 0;
	cal_dirty(&cal, "close-edit");
	test_window_settle(&cal);

	/* Mouse drag inside the right gap widens the panel and does not start a card drag. */
	gap_x = (double)(cal.view.panes.panes[CAL_PANE_PANEL].between.x + 4);
	stub_now_us += 1000000ULL;
	test_send_motion(&cal, gap_x, (double)(left_rect.y + left_rect.height / 2));
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, (double)(left_rect.y + left_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	test_send_motion(&cal, gap_x - 40.0, (double)(left_rect.y + left_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x - 40.0, (double)(left_rect.y + left_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	(void)cal_items(&count);
	test_expect("gap-drag-no-card-drop", count == 2U && cal.view.dragging < 0);
	test_expect("gap-drag-panel-340", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 340);

	/* Re-reads Work and Personal card bounds at the 340 panel width for touch-drag checks. */
	left_card = test_find_source(&cal.view, 0);
	right_card = test_find_source(&cal.view, 1);
	test_expect("touch-card-source-found", left_card != NULL && right_card != NULL);
	if (left_card == NULL || right_card == NULL) {
		test_window_release(&cal);
		return;
	}
	left_rect = left_card->rect;
	right_rect = right_card->rect;

	/*
	 * Hovers the right gap first, then touches down at left edge + 1 of Work card:
	 * cal_view_drag_begin captures the touch drag and pn_let_go immediately clears
	 * both the hover bar and the finger from panes (finger_count == 0).
	 */
	gap_x = (double)(cal.view.panes.panes[CAL_PANE_PANEL].between.x + 4);
	stub_now_us += 1000000ULL;
	test_send_motion(&cal, gap_x, 300.0);
	test_window_step(&cal, 16000ULL);
	test_expect("touch-card-pre-hover", cal.view.panes.hover_pane == (int)CAL_PANE_PANEL);
	test_send_touch_down(&cal, 1, (double)(left_rect.x + 1), (double)(left_rect.y + left_rect.height / 2));
	test_expect("touch-card-drag-captured", cal.touch_drag == 1);
	test_expect("touch-card-forgot-pane-finger", cal.view.panes.finger_count == 0U);
	test_expect("touch-card-cleared-hover", cal.view.panes.hover_pane == -1);
	test_window_step(&cal, 16000ULL);
	test_send_touch_motion(&cal, 1, (double)(cell_rect.x + cell_rect.width / 2), (double)(cell_rect.y + cell_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	test_send_touch_up(&cal, 1);
	test_window_step(&cal, 16000ULL);
	test_window_step(&cal, 16000ULL);
	(void)cal_items(&count);
	test_expect("touch-card-drop-count", count == 3U);
	test_expect("touch-card-panel-unchanged", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 340);
	cal.view.editing = 0;
	cal_dirty(&cal, "close-edit");
	test_window_settle(&cal);

	/* Touch drag starting at right edge - 1 of Personal card also drops cleanly. */
	stub_now_us += 1000000ULL;
	test_send_touch_down(&cal, 3, (double)(right_rect.x + right_rect.width - 1), (double)(right_rect.y + right_rect.height / 2));
	test_expect("touch-right-card-captured", cal.touch_drag == 1 && cal.view.panes.finger_count == 0U);
	test_window_step(&cal, 16000ULL);
	test_send_touch_motion(&cal, 3, (double)(cell_rect.x + cell_rect.width / 2), (double)(cell_rect.y + cell_rect.height / 2));
	test_window_step(&cal, 16000ULL);
	test_send_touch_up(&cal, 3);
	test_window_step(&cal, 16000ULL);
	test_window_step(&cal, 16000ULL);
	(void)cal_items(&count);
	test_expect("touch-right-card-drop-count", count == 4U);
	test_expect("touch-right-card-panel-unchanged", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 340);
	cal.view.editing = 0;
	cal_dirty(&cal, "close-edit");
	test_window_settle(&cal);

	/*
	 * After a touch drag on a card, a finger landing in the outer 32-unit band
	 * outside the right gap and swiping horizontally must still resize the pane.
	 */
	outer_x = (double)(cal.view.panes.panes[CAL_PANE_PANEL].between.x - 6);
	stub_now_us += 1000000ULL;
	test_send_touch_down(&cal, 2, outer_x, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_touch_motion(&cal, 2, outer_x - 10.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_touch_motion(&cal, 2, outer_x - 60.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_touch_up(&cal, 2);
	test_window_step(&cal, 16000ULL);
	test_expect("touch-outer-band-resized", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 400);

	test_window_release(&cal);
}

/* Verifies guide mode does 0 whole-window draws during drag after a 200 ms frame. */
static void
test_guide_mode_whole_draws(
	void)
{
	struct cal_window cal;
	struct cal_date other;
	double gap_x;
	int error;
	int i;

	/* Starts in glass mode at 1280x800 and settles animations. */
	test_open_fresh_store();
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("guide-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);

	/* Simulates one slow 200 ms whole-window frame so pn_drawn records 200000 us. */
	stub_frame_cost_us = 200000ULL;
	cal_dirty(&cal, "slow-sample");
	test_window_step(&cal, 16000ULL);
	test_expect("guide-last-whole-200ms", cal.view.panes.last_whole_us == 200000ULL);

	/* Switches to fast partial frames and clears presentation counters. */
	stub_frame_cost_us = 5000ULL;
	stub_whole_presents = 0U;
	stub_part_presents = 0U;

	/* Drags the right gap across the months in guide mode: 0 whole draws until release. */
	gap_x = (double)(cal.view.panes.panes[CAL_PANE_PANEL].between.x + 4);
	test_send_motion(&cal, gap_x, 300.0);
	test_window_step(&cal, 16000ULL);
	test_send_button(&cal, KL_BUTTON_LEFT, 1, gap_x, 300.0);
	test_window_step(&cal, 16000ULL);
	test_expect("guide-active-on-grab", cal.view.panes.dragging == 1 && cal.view.panes.drag_guide == 1);
	test_expect("guide-zero-whole-on-grab", stub_whole_presents == 0U);

	/* Also starts a cell sinking to confirm guide drags stay partial while animating. */
	other.year = 2026;
	other.month = 12;
	other.day = 30;
	cal.view.sinking = 1;
	cal.view.sink_us = stub_now_us;
	cal.view.sink_date = other;

	/* Moves 10 steps across the month view. */
	for (i = 1; i <= 10; i++) {
		test_send_motion(&cal, gap_x - (double)(i * 10), 300.0);
		test_window_step(&cal, 16000ULL);
	}
	cal.view.sinking = 0;
	test_expect("guide-zero-whole-during-drag", stub_whole_presents == 0U);
	test_expect("guide-part-draws-used", stub_part_presents >= 10U);
	test_expect("guide-width-frozen-during-drag", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 300);

	/* Releases the drag: exactly 1 whole-window draw applies the new width of 400. */
	test_send_button(&cal, KL_BUTTON_LEFT, 0, gap_x - 100.0, 300.0);
	test_window_step(&cal, 16000ULL);
	test_expect("guide-one-whole-on-release", stub_whole_presents == 1U);
	test_expect("guide-applied-width-400", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 400);
	test_expect("guide-report-ready",
		    cal.view.panes.report_ready == 1 &&
		    strcmp(cal.view.panes.report.way, "guide") == 0 &&
		    cal.view.panes.report.from == 300 &&
		    cal.view.panes.report.to == 400);
	cal_pane_flush(&cal, stub_now_us, 0);
	test_expect("guide-report-flushed", cal.view.panes.report_ready == 0);

	test_window_release(&cal);
}

/* Verifies Tab order, keyboard right-pane direction, and settings persistence across restarts. */
static void
test_keyboard_tab_and_keep(
	void)
{
	struct cal_window cal;
	uint32_t list;
	int error;
	int wait_ms;

	/* Starts cleanly in glass mode at 1280x800 with no saved settings. */
	test_open_fresh_store();
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("kbd-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);
	kl_ui_clear_focus(cal.ui);

	/* Walks Tab order: the calendars' "+", each row's "…" -> left gap -> memo -> Today -> right gap. */
	test_send_key(&cal, TEST_KEY_TAB, 1, 0U);
	test_window_step(&cal, 16000ULL);
	test_expect("tab-add-calendar", kl_ui_has_focus(cal.ui, CAL_ID_ADD_CALENDAR, 0U) == 1);
	for (list = 0; list < CAL_LISTS; list++) {
		test_send_key(&cal, TEST_KEY_TAB, 1, 0U);
		test_window_step(&cal, 16000ULL);
		test_expect("tab-row-menu", kl_ui_has_focus(cal.ui, CAL_ID_ROW_MORE + list, 0U) == 1);
	}
	test_send_key(&cal, TEST_KEY_TAB, 1, 0U);
	test_window_step(&cal, 16000ULL);
	test_expect("tab-1-left-gap", kl_ui_has_focus(cal.ui, cal.view.panes.id + CAL_PANE_CALENDARS, 0U) == 1);

	/* Shifts left gap right by 40 units (212 -> 252). */
	test_send_key(&cal, KL_KEY_RIGHT, 1, KL_MOD_SHIFT);
	test_window_step(&cal, 16000ULL);
	test_window_step(&cal, 16000ULL);
	test_expect("kbd-left-shift-right-252", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 252);

	/* Continues Tab through panel (memo) and middle (Today) to the right gap. */
	test_send_key(&cal, TEST_KEY_TAB, 1, 0U);
	test_window_step(&cal, 16000ULL);
	test_expect("tab-2-memo", kl_ui_has_focus(cal.ui, TEST_ID_MEMO_TEXT, 0U) == 1);

	test_send_key(&cal, TEST_KEY_TAB, 1, 0U);
	test_window_step(&cal, 16000ULL);
	test_expect("tab-3-today", kl_ui_has_focus(cal.ui, TEST_ID_TODAY, 0U) == 1);

	test_send_key(&cal, TEST_KEY_TAB, 1, 0U);
	test_window_step(&cal, 16000ULL);
	test_expect("tab-4-right-gap", kl_ui_has_focus(cal.ui, cal.view.panes.id + CAL_PANE_PANEL, 0U) == 1);

	/* Pressing Left on the right-hand panel widens it by 40 with Shift (300 -> 340). */
	test_send_key(&cal, KL_KEY_LEFT, 1, KL_MOD_SHIFT);
	test_window_step(&cal, 16000ULL);
	test_window_step(&cal, 16000ULL);
	test_expect("kbd-right-shift-left-340", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 340);

	/* Verifies cal_wait schedules the 500 ms delayed save and pn_tick + flush writes it. */
	wait_ms = cal_wait(&cal, stub_now_us);
	test_expect("kbd-save-wait-bounded", wait_ms > 0 && wait_ms <= 500);
	test_window_step(&cal, 600000ULL);
	cal_pane_flush(&cal, stub_now_us, 0);
	test_window_release(&cal);

	/* Reopens a fresh window and loads saved widths from HOME/.config/keiland/calendar.conf. */
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("keep-reopen-init", error == 0);
	if (error != 0)
		return;
	pn_keep_load(&cal.view.panes, "calendar");
	test_window_settle(&cal);
	test_expect("keep-loaded-left-252", pn_width(&cal.view.panes, CAL_PANE_CALENDARS) == 252);
	test_expect("keep-loaded-right-340", pn_width(&cal.view.panes, CAL_PANE_PANEL) == 340);

	test_window_release(&cal);
}

/* Runs one round of cal_loop, so that the loop itself passes the pointer's shape. */
static void
test_run_round(
	struct cal_window *cal)
{
	/* The dispatch lets one round run, and then ends the loop. */
	stub_rounds_left = 1U;
	stub_cursor = TEST_NO_CURSOR;
	stub_now_us += 16000ULL;
	(void)cal_loop(cal, 0U);
}

/* Checks that the window's menu names its steps after the view, and that the three dots open a menu with the same names under them. */
static void
test_menus(void)
{
	struct cal_window cal;
	double x;
	int error;

	/* A window, whose menu is of the months. */
	test_open_fresh_store();
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("menus-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);
	cal_menu_set(&cal);
	test_expect("menu-month", strcmp(stub_menu_back, "Previous Month") == 0);

	/* The week chosen from the menu. */
	cal_action(&cal, CAL_ACTION_WEEK);
	test_run_round(&cal);
	test_expect("menu-week", strcmp(stub_menu_back, "Previous Week") == 0);

	/* The three dots. */
	x = (double)(cal.view.more.x + 16);
	test_send_motion(&cal, x, 30.0);
	test_send_button(&cal, KL_BUTTON_LEFT, 1, x, 30.0);
	test_run_round(&cal);
	test_send_button(&cal, KL_BUTTON_LEFT, 0, x, 30.0);
	test_run_round(&cal);
	test_expect("more-rows", stub_popup_count == sizeof(cal_more) / sizeof(cal_more[0]));
	test_expect("more-week", strcmp(stub_popup_back, "Previous Week") == 0);
	test_expect("more-place", stub_popup_x == cal.view.more.x && stub_popup_y > cal.view.more.y);

	/* A new event from the menu opens the editor. */
	cal_action(&cal, CAL_ACTION_NEW);
	test_expect("menu-new", cal.view.editing);

	test_window_release(&cal);
}

/* Checks that the loop has everything read again when the computer's time zone changes, and not while an event is edited. */
static void
test_zone(void)
{
	struct cal_window cal;
	struct cal_days before;
	struct cal_days after;
	int error;

	/* A window in one zone. */
	(void)setenv("TZ", "Asia/Tokyo", 1);
	test_open_fresh_store();
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("zone-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);
	test_run_round(&cal);
	cal_model_days(&before);
	cal.zone_looked = 0;
	test_run_round(&cal);
	cal_model_days(&after);
	test_expect("zone-same", after.zone == before.zone && cal.zone_looked != 0);

	/* Another zone while an event is edited: its times stay in the zone they are shown in. */
	(void)setenv("TZ", "America/New_York", 1);
	cal_action(&cal, CAL_ACTION_NEW);
	cal.zone_looked = 0;
	test_run_round(&cal);
	cal_model_days(&after);
	test_expect("zone-editing", cal.view.editing && after.zone == before.zone);

	/* The editor closed: the new zone is taken. */
	cal.view.editing = 0;
	test_run_round(&cal);
	cal_model_days(&after);
	test_expect("zone-changed", after.zone != before.zone);

	/* The zone of the other checks again. */
	test_window_release(&cal);
	(void)unsetenv("TZ");
	(void)ce_zone_system_again();
}

/* Checks that the loop passes the shape of the gap under the pointer. */
static void
test_pointer_shape(void)
{
	struct cal_window cal;
	double panel_x;
	double list_x;
	double y;
	int error;

	/* A glass window wide enough for the calendars' list and the panel. */
	test_open_fresh_store();
	error = test_window_init(&cal, 1280U, TEST_HEIGHT, 1);
	test_expect("pointer-shape-init", error == 0);
	if (error != 0)
		return;
	test_window_settle(&cal);
	panel_x = (double)(cal.view.panes.panes[CAL_PANE_PANEL].between.x + 4);
	list_x = (double)(cal.view.panes.panes[CAL_PANE_CALENDARS].between.x + 4);
	y = (double)TEST_HEIGHT / 2.0;

	/* Each gap asks for the left and right arrows. */
	test_send_motion(&cal, panel_x, y);
	test_run_round(&cal);
	test_expect("pointer-over-panel-gap", stub_cursor == KL_CURSOR_RESIZE_WIDTH);
	test_send_motion(&cal, list_x, y);
	test_run_round(&cal);
	test_expect("pointer-over-list-gap", stub_cursor == KL_CURSOR_RESIZE_WIDTH);

	/* Away from the gaps the shape is the arrow. */
	test_send_motion(&cal, (list_x + panel_x) / 2.0, y);
	test_run_round(&cal);
	test_expect("pointer-over-month", stub_cursor == KL_CURSOR_ARROW);
	test_window_release(&cal);
}
