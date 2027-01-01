/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keyboard on Files' Today page: the page is drawn and keys are given to
 * Files as main.c gives them; the card or row the keyboard is on, and the
 * place Enter goes to, are checked.  The host's stand-ins for the compositor,
 * the settings and the file operations are those of
 * files-panes-host-test.c, built into this program without its main.
 */

#include "files.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The window's size, narrow enough that the six folder cards take two rows. */
#define TEST_WIDTH		1080
#define TEST_HEIGHT		720

/* A height the recent files lie below, so that the keyboard must scroll to them. */
#define TEST_LOW_HEIGHT		360

/* The keys. */
#define KEY_ESC			1U
#define KEY_TAB			15U
#define KEY_ENTER		28U
#define KEY_HOME		102U
#define KEY_UP			103U
#define KEY_LEFT		105U
#define KEY_RIGHT		106U
#define KEY_END			107U
#define KEY_DOWN		108U

/* The folders' cards, and the index of the first pill of the recent folders (there once folders were opened). */
#define CARD_COUNT		6
#define PILL_FIRST		100

int kl_recent_list(struct kl_recent_item *items, size_t capacity, size_t *count);

static void check(const char *name, int condition);
static void expect(const char *name, unsigned kind, int index);
static void check_hours(void);
static void key(uint32_t code, uint32_t modifiers);
static void draw(void);
static void canvas_open(int width, int height);
static int hit_rect(unsigned kind, int index, struct kl_rect *rect);
static const char *location_path(unsigned *kind);
static void write_file(const char *path);

static struct fm_app test_app;
static struct kl_canvas test_canvas;
static uint32_t *test_pixels;
static uint64_t test_now = 1000000ULL;
static unsigned test_failures;
static unsigned test_checks;
static char test_home[FM_PATH_MAX];
static char test_report[FM_PATH_MAX];
static char test_data[FM_PATH_MAX];

/*
 * Draws Today and drives the keyboard over it.
 */
int
main(
	int argc,
	char **argv)
{
	static const char *const folders[] = { "Documents", "Pictures", "Music", "Movies", "Downloads", "Projects" };
	static struct kl_text text;
	char path[FM_PATH_MAX];
	struct kl_rect first;
	struct kl_rect sixth;
	struct kl_rect rect;
	const char *where;
	unsigned kind;
	int index;
	int error;

	/* A home of its own: the six folders, and two files opened lately. */
	if (argc < 4) {
		fprintf(stderr, "usage: %s font fallback workdir\n", argv[0]);
		return 2;
	}
	(void)snprintf(test_home, sizeof(test_home), "%s/home", argv[3]);
	(void)mkdir(test_home, 0755);
	for (index = 0; index < CARD_COUNT; index++) {
		(void)snprintf(path, sizeof(path), "%s/%s", test_home, folders[index]);
		(void)mkdir(path, 0755);
	}
	(void)setenv("HOME", test_home, 1);
	(void)snprintf(path, sizeof(path), "%s/.config", test_home);
	(void)setenv("XDG_CONFIG_HOME", path, 1);
	(void)snprintf(path, sizeof(path), "%s/.local/share", test_home);
	(void)setenv("XDG_DATA_HOME", path, 1);
	(void)snprintf(test_report, sizeof(test_report), "%s/Documents/report.xyz", test_home);
	(void)snprintf(test_data, sizeof(test_data), "%s/data.xyz", test_home);
	write_file(test_report);
	write_file(test_data);

	/* Files on Today. */
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "font: %d\n", error);
		return 2;
	}
	fm_palette_set();
	error = fm_app_init(&test_app, &text, NULL);
	if (error != 0) {
		fprintf(stderr, "fm_app_init: %d\n", error);
		return 2;
	}
	canvas_open(TEST_WIDTH, TEST_HEIGHT);
	test_app.places.device_count = 0;
	draw();

	/* The layout the walk is worked out from: five folder cards on a row, the sixth under the first. */
	check("the first card is drawn", hit_rect(FM_HIT_CARD, 0, &first));
	check("the sixth card is drawn", hit_rect(FM_HIT_CARD, 5, &sixth));
	check("the sixth card is under the first", sixth.x == first.x && sixth.y > first.y);
	check("the two recent files are drawn", hit_rect(FM_HIT_RECENT, 1, &rect));

	/* No ring at the start; Esc and Enter are not the ring's. */
	expect("no ring at first", FM_HIT_NONE, -1);
	key(KEY_ENTER, 0U);
	where = location_path(&kind);
	check("Enter without a ring stays on Today", kind == FM_LOCATION_TODAY);

	/* The first arrow goes to the first card; Left and Right walk its row and stop at its ends. */
	key(KEY_RIGHT, 0U);
	expect("the first arrow: the first card", FM_HIT_CARD, 0);
	key(KEY_RIGHT, 0U);
	key(KEY_RIGHT, 0U);
	expect("Right twice", FM_HIT_CARD, 2);
	key(KEY_LEFT, 0U);
	key(KEY_LEFT, 0U);
	key(KEY_LEFT, 0U);
	expect("Left to the end and one more", FM_HIT_CARD, 0);

	/* Down and Up go to the nearest of the row below and above, and stop at the ends. */
	key(KEY_DOWN, 0U);
	expect("Down to the second row of cards", FM_HIT_CARD, 5);
	key(KEY_DOWN, 0U);
	expect("Down to the first recent file", FM_HIT_RECENT, 0);
	key(KEY_DOWN, 0U);
	key(KEY_DOWN, 0U);
	expect("Down at the bottom stays", FM_HIT_RECENT, 1);
	key(KEY_UP, 0U);
	key(KEY_UP, 0U);
	expect("Up back to the second row of cards", FM_HIT_CARD, 5);
	key(KEY_UP, 0U);
	expect("Up to the first row", FM_HIT_CARD, 0);
	key(KEY_UP, 0U);
	expect("Up at the top stays", FM_HIT_CARD, 0);
	key(KEY_RIGHT, 0U);
	key(KEY_RIGHT, 0U);
	key(KEY_RIGHT, 0U);
	key(KEY_RIGHT, 0U);
	key(KEY_DOWN, 0U);
	expect("Down from the fifth card", FM_HIT_CARD, 5);

	/* Home and End. */
	key(KEY_END, 0U);
	expect("End: the last row", FM_HIT_RECENT, 1);
	key(KEY_HOME, 0U);
	expect("Home: the first card", FM_HIT_CARD, 0);

	/* Tab and Shift+Tab walk in the order drawn, the Show all links too, and stop at the ends. */
	key(KEY_TAB, FM_MOD_SHIFT);
	expect("Shift+Tab: the folders' Show all", FM_HIT_SHOW_ALL, 0);
	key(KEY_TAB, FM_MOD_SHIFT);
	expect("Shift+Tab at the start stays", FM_HIT_SHOW_ALL, 0);
	key(KEY_TAB, 0U);
	expect("Tab: the first card", FM_HIT_CARD, 0);
	key(KEY_END, 0U);
	key(KEY_HOME, 0U);
	for (index = 0; index < 5; index++)
		key(KEY_TAB, 0U);
	expect("Tab to the sixth card", FM_HIT_CARD, 5);
	key(KEY_TAB, 0U);
	expect("Tab: the recent files' Show all", FM_HIT_SHOW_ALL, 1);
	key(KEY_TAB, 0U);
	key(KEY_TAB, 0U);
	key(KEY_TAB, 0U);
	expect("Tab at the end stays", FM_HIT_RECENT, 1);

	/* A modified arrow is not the ring's, Esc takes the ring away, and the next Tab is the first card again. */
	key(KEY_LEFT, FM_MOD_SHIFT);
	expect("Shift+Left is not the ring's", FM_HIT_RECENT, 1);
	key(KEY_ESC, 0U);
	expect("Esc takes the ring away", FM_HIT_NONE, -1);
	key(KEY_TAB, 0U);
	expect("Tab after Esc: the first card", FM_HIT_CARD, 0);

	/* A press of the pointer takes the ring away. */
	{
		struct fm_event press;

		memset(&press, 0, sizeof(press));
		press.type = FM_EVENT_BUTTON;
		press.button = FM_BUTTON_LEFT;
		press.pressed = 1;
		press.x = TEST_WIDTH - 4;
		press.y = TEST_HEIGHT - 4;
		press.time = test_now;
		fm_ui_event(&test_app, &press);
		press.pressed = 0;
		fm_ui_event(&test_app, &press);
		draw();
	}
	expect("a press takes the ring away", FM_HIT_NONE, -1);

	/* Enter on the folders' Show all opens the home folder, and the ring is gone. */
	key(KEY_TAB, 0U);
	key(KEY_TAB, FM_MOD_SHIFT);
	key(KEY_ENTER, 0U);
	where = location_path(&kind);
	check("Show all opens the home folder", kind == FM_LOCATION_FOLDER && strcmp(where, test_home) == 0);
	expect("going there takes the ring away", FM_HIT_NONE, -1);

	/* Enter on a card opens its folder. */
	fm_ui_back(&test_app);
	draw();
	key(KEY_RIGHT, 0U);
	key(KEY_RIGHT, 0U);
	key(KEY_ENTER, 0U);
	where = location_path(&kind);
	(void)snprintf(path, sizeof(path), "%s/Pictures", test_home);
	check("Enter on a card opens its folder", kind == FM_LOCATION_FOLDER && strcmp(where, path) == 0);

	/* Enter on the recent files' Show all opens Recents. */
	fm_ui_back(&test_app);
	draw();
	key(KEY_RIGHT, 0U);
	for (index = 0; index < 6; index++)
		key(KEY_TAB, 0U);
	expect("Tab to the recent files' Show all", FM_HIT_SHOW_ALL, 1);
	key(KEY_ENTER, 0U);
	(void)location_path(&kind);
	check("Show all of the recent files opens Recents", kind == FM_LOCATION_RECENTS);

	/* Enter on a recent file shows its folder with it selected, as a double click does. */
	fm_ui_back(&test_app);
	draw();
	key(KEY_END, 0U);
	check("End: a pill of the folders opened", test_app.home_key_kind == FM_HIT_CARD && test_app.home_key_index >= PILL_FIRST);
	key(KEY_UP, 0U);
	expect("Up from the pills: the second recent file", FM_HIT_RECENT, 1);
	key(KEY_UP, 0U);
	key(KEY_ENTER, 0U);
	where = location_path(&kind);
	(void)snprintf(path, sizeof(path), "%s/Documents", test_home);
	check("Enter on a recent file opens its folder", kind == FM_LOCATION_FOLDER && strcmp(where, path) == 0);
	index = fm_select_first(fm_ui_tab(&test_app));
	check("the file is selected", index >= 0 && strcmp(fm_ui_tab(&test_app)->listing.entries[index].name, "report.xyz") == 0);

	/* In a low window the page scrolls until the row reached is seen. */
	fm_ui_back(&test_app);
	canvas_open(TEST_WIDTH, TEST_LOW_HEIGHT);
	draw();
	key(KEY_END, 0U);
	key(KEY_UP, 0U);
	expect("End and Up in a low window", FM_HIT_RECENT, 1);
	check("the page scrolled", fm_ui_tab(&test_app)->scroll > 0);
	check("the row reached is seen", hit_rect(FM_HIT_RECENT, 1, &rect) &&
	    rect.y >= test_app.layout.items.y &&
	    rect.y + rect.height <= test_app.layout.items.y + test_app.layout.items.height);
	key(KEY_HOME, 0U);
	check("the first card is seen again", hit_rect(FM_HIT_CARD, 0, &rect) && rect.y >= test_app.layout.items.y);

	/* The page left open over a part of the day. */
	check_hours();

	/* The result. */
	fm_app_release(&test_app);
	kl_canvas_release(&test_canvas);
	free(test_pixels);
	kl_text_close(&text);
	if (test_failures != 0U) {
		printf("files-today-keys-host-test: FAIL (%u of %u)\n", test_failures, test_checks);
		return 1;
	}
	printf("files-today-keys-host-test: PASS (%u checks)\n", test_checks);
	return 0;
}

/*
 * Lists the two files opened lately, in place of the desktop's list.
 */
int
kl_recent_list(
	struct kl_recent_item *items,
	size_t capacity,
	size_t *count)
{
	/* The report first, then the data. */
	*count = 0U;
	if (capacity < 2U)
		return 0;
	memset(items, 0, 2U * sizeof(items[0]));
	(void)snprintf(items[0].path, sizeof(items[0].path), "%s", test_report);
	(void)snprintf(items[1].path, sizeof(items[1].path), "%s", test_data);
	*count = 2U;
	return 0;
}

/* Counts a check, and says which failed. */
static void
check(
	const char *name,
	int condition)
{
	test_checks++;
	if (condition)
		return;
	test_failures++;
	printf("FAIL: %s\n", name);
}

/* Checks where the keyboard is. */
static void
expect(
	const char *name,
	unsigned kind,
	int index)
{
	int same;

	/* The kind, and the index when there is a ring. */
	same = test_app.home_key_kind == kind;
	if (kind != FM_HIT_NONE && test_app.home_key_index != index)
		same = 0;
	check(name, same);
	if (!same)
		printf("  kind=%u index=%d\n", test_app.home_key_kind, test_app.home_key_index);
}

/* Checks that Today is gathered again once its part of the day has passed, and only then. */
static void
check_hours(
	void)
{
	time_t midnight;
	long morning;
	long evening;
	long next;
	int same;

	/* Noon, six o'clock and midnight part a day (16 June 2026 in a zone without summer time). */
	(void)setenv("TZ", "JST-9", 1);
	tzset();
	midnight = 1781535600;
	morning = fm_home_hours(midnight);
	evening = fm_home_hours(midnight + 18 * 3600);
	next = fm_home_hours(midnight + 24 * 3600);
	check("the morning lasts until noon", fm_home_hours(midnight + 12 * 3600 - 1) == morning && fm_home_hours(midnight + 12 * 3600) != morning);
	check("the evening begins at six", fm_home_hours(midnight + 18 * 3600 - 1) != evening);
	check("the evening lasts until midnight", fm_home_hours(midnight + 24 * 3600 - 1) == evening && next != evening && next != morning);
	(void)unsetenv("TZ");
	tzset();

	/* The page just gathered stays as it is at the next looks. */
	fm_home_gather(&test_app);
	test_now += 3000U;
	fm_ui_tick(&test_app, test_now);
	(void)snprintf(test_app.dashboard.greeting, sizeof(test_app.dashboard.greeting), "kept");
	test_app.dirty = 0;
	test_now += 3000U;
	fm_ui_tick(&test_app, test_now);
	same = strcmp(test_app.dashboard.greeting, "kept") == 0;
	check("the page is not gathered again in the same hours", same && test_app.dirty == 0);

	/* Gathered in another part of the day: its greeting is made again and drawn. */
	test_app.dashboard.hours--;
	test_now += 3000U;
	fm_ui_tick(&test_app, test_now);
	same = strncmp(test_app.dashboard.greeting, "Good ", 5U) == 0;
	check("the page is gathered again in other hours", same && test_app.dirty != 0);

	/* A window last drawn on another day is drawn again. */
	test_app.dirty = 0;
	test_app.hours -= 3;
	test_now += 3000U;
	fm_ui_tick(&test_app, test_now);
	check("the window is drawn again on another day", test_app.dirty != 0);
}

/* Presses and releases a key, and draws the frame it asks for. */
static void
key(
	uint32_t code,
	uint32_t modifiers)
{
	struct fm_event event;

	/* The press, as main.c gives it. */
	memset(&event, 0, sizeof(event));
	event.type = FM_EVENT_KEY;
	event.key = code;
	event.modifiers = modifiers;
	event.pressed = 1;
	test_now += 1000ULL;
	event.time = test_now;
	fm_ui_event(&test_app, &event);

	/* Its release. */
	event.pressed = 0;
	fm_ui_event(&test_app, &event);
	draw();
}

/* Draws a whole frame. */
static void
draw(void)
{
	test_app.dirty = 1;
	fm_ui_draw(&test_app, &test_canvas);
}

/* Makes the canvas of a window of a size. */
static void
canvas_open(
	int width,
	int height)
{
	int error;

	/* The last one goes. */
	if (test_pixels != NULL) {
		kl_canvas_release(&test_canvas);
		free(test_pixels);
	}

	/* The new one. */
	test_pixels = calloc((size_t)width * (size_t)height, sizeof(test_pixels[0]));
	if (test_pixels == NULL)
		exit(2);
	error = kl_canvas_init(&test_canvas, test_pixels, (size_t)width, width, height);
	if (error != 0)
		exit(2);
}

/* Finds a region of the last frame; returns 1 when it is there. */
static int
hit_rect(
	unsigned kind,
	int index,
	struct kl_rect *rect)
{
	int position;

	/* The first recorded of its kind and index. */
	memset(rect, 0, sizeof(*rect));
	for (position = 0; position < test_app.hit_count; position++) {
		if (test_app.hits[position].kind != kind || test_app.hits[position].index != index)
			continue;
		*rect = test_app.hits[position].rect;
		return 1;
	}
	return 0;
}

/* The path and kind of the place the tab shows. */
static const char *
location_path(
	unsigned *kind)
{
	struct fm_tab *tab;

	tab = fm_ui_tab(&test_app);
	*kind = tab->history[tab->history_index].location.kind;
	return tab->history[tab->history_index].location.path;
}

/* Writes a small file that nothing opens (bytes that are not text). */
static void
write_file(
	const char *path)
{
	static const unsigned char bytes[] = { 0x00, 0x01, 0x02, 0xff, 0x00, 0x7f };
	FILE *file;

	file = fopen(path, "wb");
	if (file == NULL)
		exit(2);
	(void)fwrite(bytes, 1, sizeof(bytes), file);
	(void)fclose(file);
}
