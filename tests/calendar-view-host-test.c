/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws Calendar's view (userland/desktop/calendar/view.c) on
 * the host into pictures at chosen times, and drives it as the window
 * would: the start, a date clicked, a kind of event dragged onto a date and
 * the cell sinking, the memo typed in and dragged onto a date, the event kept double clicked
 * and double tapped on its pill to edit it, a click where a day
 * has no item opening a new event in the months, the week and the day and in
 * a window too narrow for the panel (the editor over the months), the next
 * month, a calendar hidden, the motion reduced, the cards on glass, and a
 * weekly and a three day event: a turn of the series opened, its title and
 * time saved on every turn, and Delete asking first.  The
 * "CALENDAR" lines the view logs are checked.  The months, the editor, the
 * week and the day are drawn in Japanese and in German too, and no text of
 * the program may be cut there.  At 125 %, a day's cell and the card of the day
 * chosen drawn again alone must leave the whole frame's pixels.  Events of
 * accounts are given to the model and drawn with their marks, light and dark,
 * at 100 % and 125 %; a click on one chooses its day and opens no editor.
 *
 *     calendar-view-host-test FONT FALLBACK PREFIX FOLDER
 *
 * Today is fixed at 2026-10-05.  Writes PREFIX-NAME.ppm for each picture
 * (PREFIX-NAME.pam and .panels on glass) and prints "PASS name" or "FAIL
 * name ..." for each check; exits with 1 when one failed.
 */

#include "userland/desktop/calendar/calendar.h"
#include "userland/desktop/calendar/model.h"
#include "userland/desktop/calendar/editor.h"
#include "userland/desktop/calendar/side.h"
#include "userland/desktop/calendar/core/ical.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* libkeiland's theme made the appearance's (internal to it). */
void keiui_theme_set(unsigned appearance, unsigned accent);

/* The long title of an account's event, cut before its mark: 20 characters. */
#define TEST_LONG_TITLE		"来週の打ち合わせの資料を確認して共有する"

/* The window's size, and where its months' cells are (the months' card at 236, its band at 102, cells 99 by 105). */
#define TEST_WIDTH		1280
#define TEST_HEIGHT		800
#define TEST_SHORT_HEIGHT	680

/* A window so short that the menu of a low row opens over it. */
#define TEST_SHORT_MENU		388
#define TEST_SCROLL_MENU	348

/* A point of the sidebar where nothing is, under its rows. */
#define TEST_MENU_AWAY_X	60
#define TEST_MENU_AWAY_Y	600

/* The scale the parts of a frame are drawn at (125 %, in 96ths), and the window's size in pixels there. */
#define TEST_SCALE		120U
#define TEST_SCALED_WIDTH	1600
#define TEST_SCALED_HEIGHT	1000

#define TEST_GRID_X		248
#define TEST_GRID_Y		102
#define TEST_COLUMN		99
#define TEST_ROW		105

/* The editor's Save in the panel (x 980, the editor inset 14; its buttons at the panel's bottom). */
#define TEST_SAVE_X		1226
#define TEST_SAVE_Y		770
#define TEST_CANCEL_X		(TEST_SAVE_X - 78)

/*
 * The narrower window, with no room for the panel, and its editor's Save
 * over the months (the months' card 676 wide from 224 less the gap, the
 * card 300 wide at its right, the editor inset 14, its buttons at the bottom).
 */
#define TEST_NARROW_WIDTH	900
#define TEST_NARROW_SAVE_X	834
#define TEST_NARROW_SAVE_Y	758

/* The buttons of the question on a repeating event (from a turn after the first: one, later, all, cancel). */
#define TEST_ASK_X		1130
#define TEST_ASK_ALL_Y		196
#define TEST_ASK_CANCEL_Y	236

/* The week's and the day's band (the months' card at 224, 744 wide, under the bar and the days' row). */
#define TEST_LIST_X		224
#define TEST_LIST_Y		90
#define TEST_WEEK_COLUMN	(744 / 7)

/* A new event's cell in the window's months: Saturday 24 October, low in its cell where it has no item. */
#define TEST_BLANK_X		(TEST_GRID_X + 6 * TEST_COLUMN + TEST_COLUMN / 2)
#define TEST_BLANK_Y		(TEST_GRID_Y + 3 * TEST_ROW + TEST_ROW - 12)

/* The program's texts cut while a language is drawn. */
static int test_watch_cuts;
static int test_cuts;

/* The log the view wrote, for the checks. */
static char test_log[32768];
static size_t test_log_length;

/* The checks that failed. */
static int test_failures;

/* The appearance libkeiland is told, and the widest the long title was drawn past its start. */
static unsigned test_appearance = KL_APPEARANCE_LIGHT;
static int test_long_right;
static int test_long_cut;

/* Where the line of a day with nothing was drawn last, and how often. */
static int test_nothing_baseline;
static unsigned test_nothing_count;

/* The frame's time. */
static uint64_t test_now = 1000000000U;
static int test_menu_height = TEST_HEIGHT;

/* The window's width the frames are drawn at. */
static int test_width = TEST_WIDTH;

int main(int argc, char **argv);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
static void test_day_card(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style);
size_t __real_kl_text_fit(struct kl_text *text, const char *string, unsigned pixels, int bold, int width, char *out, size_t size);
size_t __wrap_kl_text_fit(struct kl_text *text, const char *string, unsigned pixels, int bold, int width, char *out, size_t size);
static void test_language(const struct kl_style *style, const struct cal_date *today, const char *prefix, const char *language);
static void test_clock(const struct kl_style *style, const struct cal_date *today);
static time_t test_moment(int month, int day, int hour, int minute, int second);
static int test_same(const struct cal_date *date, int year, int month, int day);
static int test_cell(const struct cal_view *view, int month, int day);
static void test_cut(struct kl_text *text, const char *string, unsigned pixels, int bold, int width);
static void test_scaled_parts(const struct kl_style *style, const struct cal_date *today);
static int test_calendar_data_load(const char *folder, const struct cal_date *today);
static void test_repeats(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const char *prefix, const char *folder);
static void test_put(const char *folder, const char *name, const char *lines);
static void test_accounts(const struct kl_style *style, const struct cal_date *today, const char *prefix, const char *folder);
static struct cal_part *test_account_part(struct ce_ics **ics);
static void test_sidebar(const struct kl_style *style, const struct cal_date *today, const char *prefix, const char *folder);
static void test_folder_calendars(const struct kl_style *style, const struct cal_date *today, const char *prefix, const char *folder);
static void test_menu(const struct kl_style *style, const struct cal_date *today, const char *prefix, const char *folder);
static void test_menu_names(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const char *prefix, const char *root);
static void test_menu_rows(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const char *prefix, const char *root);
static void test_menu_presses(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const char *prefix);
static void test_menu_delete(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const char *prefix, const char *root);
static void test_menu_language(const struct kl_style *style, const struct cal_date *today, const char *prefix, const char *language, const char *root);
static void test_copy_card(const struct kl_style *style, const struct cal_date *today, const char *prefix, const char *folder);
static void test_copy_language(const struct kl_style *style, const struct cal_date *today, const char *prefix, const char *language);
static int test_copy_menu(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const char *key);
static void test_menu_frame(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int height);
static void test_menu_key(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, uint32_t key, unsigned modifiers);
static struct kl_rect test_menu_open(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int y);
static void test_menu_plus(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style);
static int test_menu_choice(struct cal_view *view, unsigned kind, const char *key, int shown, long value);
static unsigned test_menu_count(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int y);
static unsigned test_menu_list(const char *name);
static int test_menu_there(const char *root, const char *path);
static void test_menu_clear(struct cal_view *view);
static struct cal_part *test_sidebar_part(size_t count, struct ce_ics **ics);
static void test_sidebar_accounts(struct cal_view *view, struct cal_account *accounts, unsigned mark);
static void test_sidebar_frame(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height);
static void test_sidebar_click(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int x, int y);
static void test_sidebar_picture(const struct cal_date *today, const struct kl_style *style, const char *prefix, const char *name, const char *language, int width, int height, unsigned scale);
static void test_type(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int x, int y);
static void test_expect(const char *name, int good);
static void test_frame(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style);
static void test_click(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int x, int y);
static void test_double(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int x, int y, int finger);
static void test_check(const char *name, const char *expected);
static void test_has(const char *name, const char *expected);
static void test_absent(const char *name, const char *unexpected);
static void test_narrow(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const char *prefix);
static int test_save(struct cal_view *view, const struct kl_canvas *canvas, const char *prefix, const char *name, int glass);

/*
 * Draws and drives the view and checks what it logged.
 */
int
main(
	int argc,
	char **argv)
{
	static const char *const sinks[] = { "sink-0", "sink-1", "sink-2" };
	static const uint32_t memo_keys[] = { KL_KEY_SPACE, 24U, 37U };
	struct cal_date today;
	struct kl_canvas canvas;
	struct kl_canvas short_canvas;
	struct kl_style style;
	struct kl_style short_style;
	struct kl_text text;
	struct cal_view view;
	struct kl_ui *ui;
	uint32_t *pixels;
	size_t count;
	size_t kept;
	int error;
	int i;

	/* The fonts and the prefix of the pictures. */
	if (argc != 5) {
		fprintf(stderr, "usage: calendar-view-host-test FONT FALLBACK PREFIX FOLDER\n");
		return 2;
	}

	/* The fonts. */
	kl_text_companions("userland/desktop/fonts/mahora/Mahora-Bold.ttf", "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "calendar-view-host-test: fonts error=%d\n", error);
		return 2;
	}

	/* The frame. */
	pixels = calloc((size_t)TEST_WIDTH * TEST_HEIGHT, sizeof(pixels[0]));
	if (pixels == NULL)
		return 2;

	error = kl_canvas_init(&canvas, pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0)
		return 2;

	/* The shorter window's canvas, on the same pixels. */
	error = kl_canvas_init(&short_canvas, pixels, TEST_WIDTH, TEST_WIDTH, TEST_SHORT_HEIGHT);
	if (error != 0)
		return 2;

	/* The input and the style. */
	ui = kl_ui_create();
	if (ui == NULL)
		return 2;
	style.canvas = &canvas;
	style.text = &text;
	style.theme = kl_theme_default();
	style.glass = 0;
	short_style = style;
	short_style.canvas = &short_canvas;

	/* The view at the start: October 2026 in view, the 5th chosen. */
	today.year = 2026;
	today.month = 10;
	today.day = 5;
	error = test_calendar_data_load(argv[4], &today);
	if (error != 0) {
		fprintf(stderr, "calendar-view-host-test: store error=%d\n", error);
		return 2;
	}
	error = cal_view_init(&view, &today, test_now);
	if (error != 0) {
		fprintf(stderr, "calendar-view-host-test: view error=%d\n", error);
		return 2;
	}

	/* Its first frames. */
	test_frame(&view, ui, &style);
	test_frame(&view, ui, &style);
	(void)test_save(&view, &canvas, argv[3], "start", 0);
	test_check("start", "READY today=2026-10-05");

	/* A date clicked (the 14th, Wednesday of the third week). */
	test_click(&view, ui, &style, TEST_GRID_X + 3 * TEST_COLUMN + 49, TEST_GRID_Y + 52 + 2 * TEST_ROW + 52);
	test_has("blank-month", "BLANK date=2026-10-14 mode=Month");
	test_has("blank-new", "EDIT new list=Work");
	test_check("select", "SELECT date=2026-10-14");
	test_now += 660000U;
	test_frame(&view, ui, &style);
	(void)test_save(&view, &canvas, argv[3], "selected", 0);

	/* The click was where the 14th has no item, so a new event of the 14th opened; Cancel closes it. */
	test_click(&view, ui, &style, TEST_CANCEL_X, TEST_SAVE_Y);
	test_check("blank-cancel", "EDIT cancel");

	/* The Work card dragged onto the 22nd: the cell sinks, three frames. */
	test_now += 2000000U;
	(void)kl_ui_pointer_motion(ui, 1048.0, 160.0);
	(void)kl_ui_pointer_button(ui, 1, test_now);
	test_frame(&view, ui, &style);
	(void)kl_ui_pointer_motion(ui, 900.0, 300.0);
	test_frame(&view, ui, &style);
	(void)kl_ui_pointer_motion(ui, TEST_GRID_X + 4 * TEST_COLUMN + 49, TEST_GRID_Y + 52 + 3 * TEST_ROW + 52);
	test_frame(&view, ui, &style);
	(void)test_save(&view, &canvas, argv[3], "drag", 0);
	(void)kl_ui_pointer_button(ui, 0, test_now + 20000U);
	test_frame(&view, ui, &style);
	test_frame(&view, ui, &style);
	test_check("drop", "SELECT date=2026-10-22\nEDIT open index=");
	for (i = 0; i < 3; i++) {
		/* One frame of the sink. */
		(void)test_save(&view, &canvas, argv[3], sinks[i], 0);
		test_now += 100000U;
		test_frame(&view, ui, &style);
	}

	/* The editor: Save keeps the new event at 09:00 on the 22nd. */
	(void)test_save(&view, &canvas, argv[3], "editor", 0);
	test_now += 1000000U;
	test_click(&view, ui, &style, TEST_SAVE_X, TEST_SAVE_Y);
	test_check("save", "list=Work date=2026-10-22 all_day=1 start=540 end=600 error=0");

	/* The event kept, double clicked on its pill on the 22nd, opens in the editor; Cancel changes nothing. */
	(void)cal_items(&count);
	test_double(&view, ui, &style, TEST_GRID_X + 4 * TEST_COLUMN + 49, TEST_GRID_Y + 52 + 3 * TEST_ROW + 39, 0);
	test_check("pill-open", "EDIT open index=");
	test_click(&view, ui, &style, TEST_SAVE_X - 78, TEST_SAVE_Y);
	test_check("pill-cancel", "EDIT cancel");

	/* Double tapped by a finger, it opens again, and Save keeps it in its place (no new item). */
	test_double(&view, ui, &style, TEST_GRID_X + 4 * TEST_COLUMN + 49, TEST_GRID_Y + 52 + 3 * TEST_ROW + 39, 1);
	test_check("pill-tap", "EDIT open index=");
	(void)test_save(&view, &canvas, argv[3], "pill-editor", 0);
	test_click(&view, ui, &style, TEST_SAVE_X, TEST_SAVE_Y);
	(void)cal_items(&kept);
	test_check("pill-save", "list=Work date=2026-10-22 all_day=1 start=540 end=600 error=0");
	if (kept != count) {
		printf("FAIL pill-count before=%zu after=%zu\n", count, kept);
		test_failures++;
	} else {
		printf("PASS pill-count\n");
	}

	/* A double click on the cell beside its pills opens no item, but the new event its first click opened; Cancel closes it. */
	test_double(&view, ui, &style, TEST_GRID_X + 4 * TEST_COLUMN + 49, TEST_GRID_Y + 52 + 3 * TEST_ROW + 12, 0);
	test_has("blank-double", "BLANK date=2026-10-22 mode=Month");
	test_absent("pill-none", "EDIT open");
	test_click(&view, ui, &style, TEST_CANCEL_X, TEST_SAVE_Y);
	test_check("blank-double-cancel", "EDIT cancel");

	/* A window too narrow for the panel: a click where a day has no item opens the editor over the months. */
	test_narrow(&view, ui, &style, argv[3]);

	/* The memo: a click after its last line's end gives it the keyboard with the caret there, " ok" is typed, then it is dragged by its header onto the 26th. */
	test_now += 1000000U;
	test_click(&view, ui, &style, 1240, 500);
	for (i = 0; i < 3; i++) {
		/* One key: Space, O, K. */
		(void)kl_ui_key(ui, memo_keys[i], 1, 0U);
		test_frame(&view, ui, &style);
	}

	/* The memo's header pressed, moved over the 26th and let go. */
	(void)kl_ui_pointer_motion(ui, 1050.0, 417.0);
	(void)kl_ui_pointer_button(ui, 1, test_now);
	test_frame(&view, ui, &style);
	(void)kl_ui_pointer_motion(ui, 700.0, 500.0);
	test_frame(&view, ui, &style);
	(void)kl_ui_pointer_motion(ui, TEST_GRID_X + TEST_COLUMN + 49, TEST_GRID_Y + 52 + 4 * TEST_ROW + 52);
	test_frame(&view, ui, &style);
	(void)test_save(&view, &canvas, argv[3], "memo-drag", 0);
	(void)kl_ui_pointer_button(ui, 0, test_now + 20000U);
	test_frame(&view, ui, &style);
	test_frame(&view, ui, &style);
	test_check("memo", "MEMO date=2026-10-26 length=85");
	test_now += 700000U;
	test_frame(&view, ui, &style);
	(void)test_save(&view, &canvas, argv[3], "memo", 0);

	/* The next month: November chosen, the months glide to it. */
	test_now += 1000000U;
	test_click(&view, ui, &style, 306, 42);
	test_check("next", "SELECT date=2026-11-26");
	for (i = 0; i < 40; i++) {
		/* The glide and the turn. */
		test_now += 16000U;
		test_frame(&view, ui, &style);
	}

	/* November in view. */
	(void)test_save(&view, &canvas, argv[3], "november", 0);

	/* Work hidden from the sidebar. */
	test_click(&view, ui, &style, 100, 144);
	test_check("hide", "LIST Work shown=0");
	(void)test_save(&view, &canvas, argv[3], "hidden", 0);

	/* The motion reduced: today is chosen at once. */
	cal_view_action(&view, CAL_ACTION_MOTION, test_now);
	test_check("motion", "MOTION reduced=1");
	cal_view_action(&view, CAL_ACTION_TODAY, test_now);
	for (i = 0; i < 40; i++) {
		/* The months move at once too. */
		test_now += 16000U;
		test_frame(&view, ui, &style);
	}

	/* Today chosen. */
	test_check("reduced", "SELECT date=2026-10-05");
	(void)test_save(&view, &canvas, argv[3], "reduced", 0);

	/* The week and the day of the day chosen, then the months again. */
	test_now += 1000000U;
	test_click(&view, ui, &style, 596, 30);
	test_check("week", "MODE Week");
	(void)test_save(&view, &canvas, argv[3], "week", 0);

	/* In the week, a click on an item's row opens it, not a new event; Cancel closes it. */
	test_click(&view, ui, &style, TEST_LIST_X + TEST_WEEK_COLUMN + 50, TEST_LIST_Y + 55);
	test_has("week-row", "EDIT open index=");
	test_absent("week-row-only", "BLANK");

	/* The frame the window draws again for the editor opened, then Cancel. */
	test_frame(&view, ui, &style);
	test_click(&view, ui, &style, TEST_CANCEL_X, TEST_SAVE_Y);
	test_check("week-row-cancel", "EDIT cancel");

	/* Under Wednesday the 7th, which has no item: a new event of the 7th, of the first calendar shown (Work is hidden); Cancel closes it. */
	test_click(&view, ui, &style, TEST_LIST_X + 3 * TEST_WEEK_COLUMN + 50, TEST_LIST_Y + 300);
	test_has("blank-week", "BLANK date=2026-10-07 mode=Week");
	test_check("blank-week-new", "EDIT new list=Personal");

	/* The frame the window draws again for the editor opened, then Cancel. */
	test_frame(&view, ui, &style);
	(void)test_save(&view, &canvas, argv[3], "week-new", 0);
	test_click(&view, ui, &style, TEST_CANCEL_X, TEST_SAVE_Y);
	test_check("blank-week-cancel", "EDIT cancel");

	/* Back and forward go by a week in the week; the one of September 27 goes over into October, and its heading has both months. */
	test_click(&view, ui, &style, 256, 30);
	test_expect("week-back", view.selected.month == 9 && view.selected.day == 30);
	test_now += 1000000U;
	test_frame(&view, ui, &style);
	(void)test_save(&view, &canvas, argv[3], "week-months", 0);
	test_click(&view, ui, &style, 294, 30);
	test_expect("week-forward", view.selected.month == 10 && view.selected.day == 7);

	/* Month View of the sidebar shows the months again; then the week as before. */
	test_click(&view, ui, &style, 80, 29);
	test_check("place-month", "MODE Month");
	test_click(&view, ui, &style, 596, 30);

	/* The day; back and forward go by a day. */
	test_now += 1000000U;
	test_click(&view, ui, &style, 657, 30);
	test_check("day", "MODE Day");
	test_click(&view, ui, &style, 256, 30);
	test_expect("day-back", view.selected.day == 6);
	test_click(&view, ui, &style, 294, 30);
	test_expect("day-forward", view.selected.day == 7);
	test_now += 1000000U;
	test_frame(&view, ui, &style);
	(void)test_save(&view, &canvas, argv[3], "day", 0);

	/* Anywhere under the day's name (the 7th chosen, with no item): a new event of the 7th; Cancel closes it. */
	test_click(&view, ui, &style, 600, TEST_LIST_Y + 400);
	test_has("blank-day", "BLANK date=2026-10-07 mode=Day");
	test_check("blank-day-new", "EDIT new list=Personal");

	/* The frame the window draws again for the editor opened, then Cancel. */
	test_frame(&view, ui, &style);
	test_click(&view, ui, &style, TEST_CANCEL_X, TEST_SAVE_Y);
	test_check("blank-day-cancel", "EDIT cancel");
	test_now += 1000000U;
	test_click(&view, ui, &style, 533, 30);
	test_check("month", "MODE Month");

	/* A shorter window (the desktop's 800 less the title bar): the memo shortens so that the day chosen still shows. */
	kl_ui_begin(ui, test_now);
	cal_view_draw(&view, ui, &short_style, TEST_WIDTH, TEST_SHORT_HEIGHT, test_now);
	(void)kl_ui_end(ui, test_now);
	(void)test_save(&view, &short_canvas, argv[3], "short", 0);

	/* Shorter still, a pixel at a time: the card of a day with nothing holds its line or is not drawn. */
	test_day_card(&view, ui, &short_style);

	/* On glass: the cards with the desktop between. */
	cal_view_action(&view, CAL_ACTION_MOTION, test_now);
	view.glass = 1;
	style.glass = 1;
	test_frame(&view, ui, &style);
	(void)test_save(&view, &canvas, argv[3], "glass", 1);

	/* The same views in other languages. */
	cal_view_release(&view);
	style.glass = 0;
	test_language(&style, &today, argv[3], "ja");
	test_language(&style, &today, argv[3], "de");
	test_language(&style, &today, argv[3], "es");
	test_language(&style, &today, argv[3], "fr");
	test_language(&style, &today, argv[3], "zh");

	/* The parts of a frame drawn again at another scale. */
	test_scaled_parts(&style, &today);

	/* The clock passing midnight, set, and in another zone. */
	test_clock(&style, &today);

	/* A repeating and a long event. */
	test_log_length = 0;
	test_log[0] = '\0';
	view.glass = 0;
	test_repeats(&view, ui, &style, argv[3], argv[4]);

	/* Events of accounts beside the store's. */
	test_accounts(&style, &today, argv[3], argv[4]);

	/* The accounts' calendars in the sidebar. */
	test_sidebar(&style, &today, argv[3], argv[4]);
	test_folder_calendars(&style, &today, argv[3], argv[4]);
	test_menu(&style, &today, argv[3], argv[4]);
	test_copy_card(&style, &today, argv[3], argv[4]);

	/* Everything goes. */
	cal_view_release(&view);
	cal_model_close();
	cal_store_close();
	kl_ui_destroy(ui);
	kl_canvas_release(&canvas);
	kl_canvas_release(&short_canvas);
	free(pixels);
	kl_text_close(&text);

	/* Reports whether every check passed. */
	if (test_failures != 0) {
		printf("calendar-view-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("calendar-view-host-test: PASS\n");
	return 0;
}

/*
 * One event of the test data: its month counted from today's (-1 the one
 * before), its day of that month (0 for today itself), its calendar, its
 * title and its time (NULL for all day).
 */
struct cal_event {
	int month_offset;
	int day;
	unsigned list;
	const char *title;
	const char *time;
};

/* The events. */
static const struct cal_event data_events[] = {
	{ -1, 3, CAL_WORK, "Kick-off", "10:00" },
	{ -1, 11, CAL_FAMILY, "Sports Day", NULL },
	{ -1, 17, CAL_STUDY, "Essay Due", "17:00" },
	{ -1, 24, CAL_PERSONAL, "Dentist", "09:30" },
	{ 0, 0, CAL_WORK, "Design Review", "11:00" },
	{ 0, 0, CAL_PERSONAL, "Gym", "18:30" },
	{ 0, 2, CAL_WORK, "Team Meeting", "10:00" },
	{ 0, 6, CAL_PERSONAL, "Doctor Appointment", "15:30" },
	{ 0, 6, CAL_STUDY, "Study Session", "19:00" },
	{ 0, 9, CAL_FAMILY, "Kids' Event", NULL },
	{ 0, 12, CAL_WORK, "Project Review", "14:00" },
	{ 0, 13, CAL_STUDY, "Library", "16:00" },
	{ 0, 16, CAL_WORK, "1:1 with Ken", "13:00" },
	{ 0, 16, CAL_PERSONAL, "Concert", "19:30" },
	{ 0, 19, CAL_FAMILY, "Grandma's Birthday", NULL },
	{ 0, 21, CAL_WORK, "Sprint Planning", "10:00" },
	{ 0, 21, CAL_STUDY, "Lecture", "18:00" },
	{ 0, 21, CAL_FAMILY, "Parents' Meeting", "19:30" },
	{ 0, 23, CAL_PERSONAL, "Yoga", "07:00" },
	{ 0, 26, CAL_STUDY, "Exam Prep", "20:00" },
	{ 0, 28, CAL_WORK, "Quarterly Report", NULL },
	{ 0, 30, CAL_FAMILY, "Halloween Party", "17:00" },
	{ 1, 2, CAL_WORK, "Team Meeting", "10:00" },
	{ 1, 5, CAL_STUDY, "Exam", "09:00" },
	{ 1, 8, CAL_FAMILY, "Trip to Hakone", NULL },
	{ 1, 9, CAL_FAMILY, "Trip to Hakone", NULL },
	{ 1, 14, CAL_PERSONAL, "Haircut", "11:00" },
	{ 1, 20, CAL_WORK, "Release", NULL },
	{ 1, 27, CAL_PERSONAL, "Dinner with Aiko", "19:00" },
	{ 2, 4, CAL_WORK, "Year Plan", "10:00" },
	{ 2, 12, CAL_STUDY, "Final Exam", "09:00" },
	{ 2, 24, CAL_FAMILY, "Christmas Eve", NULL },
	{ 2, 31, CAL_PERSONAL, "New Year's Eve", NULL }
};

/*
 * Drives today from the clock while the view stays open: a midnight, the end
 * of a month, a clock set back and on, another time zone, another day chosen,
 * months scrolled away and an event in the editor.
 */
static void
test_clock(
	const struct kl_style *style,
	const struct cal_date *today)
{
	struct cal_view view;
	struct kl_ui *ui;
	time_t moment;
	int changed;
	int error;
	int place;
	int seen;
	int x;

	/* A view of its own, nine hours ahead of universal time. */
	ui = kl_ui_create();
	error = cal_view_init(&view, today, test_now);
	if (ui == NULL || error != 0) {
		test_expect("clock-open", 0);
		return;
	}
	(void)setenv("TZ", "JST-9", 1);
	tzset();
	test_frame(&view, ui, style);
	test_frame(&view, ui, style);
	test_log_length = 0;
	test_log[0] = '\0';

	/* The last second of the day changes nothing. */
	place = view.scroll_to;
	x = view.today_x;
	changed = cal_view_clock(&view, test_moment(10, 5, 23, 59, 59), test_now);
	test_expect("clock-before", !changed && test_same(&view.today, 2026, 10, 5));

	/* Midnight: today, its mark and the day chosen move on, the months stay. */
	changed = cal_view_clock(&view, test_moment(10, 6, 0, 0, 0), test_now);
	test_expect("clock-midnight", changed && test_same(&view.today, 2026, 10, 6));
	test_expect("clock-midnight-chosen", test_same(&view.selected, 2026, 10, 6) && view.scroll_to == place);
	test_frame(&view, ui, style);
	test_expect("clock-midnight-mark", view.today_x > x);
	changed = cal_view_clock(&view, test_moment(10, 6, 0, 0, 1), test_now);
	test_expect("clock-once", !changed);

	/* Another day chosen stays chosen; Today then goes to the new day. */
	cal_view_select(&view, today, test_now);
	changed = cal_view_clock(&view, test_moment(10, 7, 9, 0, 0), test_now);
	test_expect("clock-other-chosen", changed && test_same(&view.today, 2026, 10, 7) && test_same(&view.selected, 2026, 10, 5));
	cal_view_action(&view, CAL_ACTION_TODAY, test_now);
	test_expect("clock-action", test_same(&view.selected, 2026, 10, 7));

	/* The clock set back two days. */
	changed = cal_view_clock(&view, test_moment(10, 5, 12, 0, 0), test_now);
	test_expect("clock-back", changed && test_same(&view.today, 2026, 10, 5) && test_same(&view.selected, 2026, 10, 5));

	/* The same moment in a zone where it is the day before. */
	changed = cal_view_clock(&view, test_moment(10, 6, 3, 0, 0), test_now);
	test_expect("clock-zone-before", changed && test_same(&view.today, 2026, 10, 6));
	moment = test_moment(10, 6, 3, 0, 0);
	(void)setenv("TZ", "UTC0", 1);
	tzset();
	changed = cal_view_clock(&view, moment, test_now);
	test_expect("clock-zone", changed && test_same(&view.today, 2026, 10, 5) && test_same(&view.selected, 2026, 10, 5));

	/* An event in the editor: its day stays chosen. */
	view.editing = 1;
	changed = cal_view_clock(&view, test_moment(10, 6, 0, 0, 0), test_now);
	test_expect("clock-editing", changed && test_same(&view.today, 2026, 10, 6) && test_same(&view.selected, 2026, 10, 5));
	view.editing = 0;

	/* Slept over the end of the year's months: today's month comes into view. */
	cal_view_action(&view, CAL_ACTION_TODAY, test_now);
	test_now += 2000000U;
	test_frame(&view, ui, style);
	test_frame(&view, ui, style);
	changed = cal_view_clock(&view, test_moment(12, 20, 8, 0, 0), test_now);
	test_expect("clock-month", changed && test_same(&view.selected, 2026, 12, 20));
	for (place = 0; place < 40; place++) {
		test_now += 50000U;
		test_frame(&view, ui, style);
	}
	seen = test_cell(&view, 12, 20);
	test_expect("clock-month-seen", seen);

	/* The months scrolled away by the user stay where they are. */
	view.scroll_to = 3;
	view.scroll_glide = 0;
	test_frame(&view, ui, style);
	test_frame(&view, ui, style);
	seen = test_cell(&view, 12, 20);
	place = view.scroll_to;
	changed = cal_view_clock(&view, test_moment(12, 21, 0, 0, 0), test_now);
	test_expect("clock-scrolled", !seen && changed && view.scroll_to == place && test_same(&view.selected, 2026, 12, 21));

	/* Everything goes, and the zone of the machine comes back. */
	(void)unsetenv("TZ");
	tzset();
	cal_view_release(&view);
	kl_ui_destroy(ui);
}

/* Gives a moment of 2026 in the local time. */
static time_t
test_moment(
	int month,
	int day,
	int hour,
	int minute,
	int second)
{
	struct tm local;

	memset(&local, 0, sizeof(local));
	local.tm_year = 126;
	local.tm_mon = month - 1;
	local.tm_mday = day;
	local.tm_hour = hour;
	local.tm_min = minute;
	local.tm_sec = second;
	local.tm_isdst = -1;
	return mktime(&local);
}

/* Tells whether a date is the one named. */
static int
test_same(
	const struct cal_date *date,
	int year,
	int month,
	int day)
{
	return date->year == year && date->month == month && date->day == day;
}

/* Tells whether the last frame drew the own cell of a day of 2026. */
static int
test_cell(
	const struct cal_view *view,
	int month,
	int day)
{
	size_t index;
	int same;

	for (index = 0; index < view->cell_count; index++) {
		same = test_same(&view->cells[index].date, 2026, month, day);
		if (same && view->cells[index].inside)
			return 1;
	}
	return 0;
}

/*
 * Draws the months at 125 %, then each day's cell and the card of the day
 * chosen again alone, as the window does when the pointer goes onto a cell
 * or a day is chosen, and checks that the frame keeps every pixel.
 */
static void
test_scaled_parts(
	const struct kl_style *style,
	const struct cal_date *today)
{
	struct cal_view view;
	struct kl_canvas canvas;
	struct kl_style scaled;
	struct kl_rect parts[CAL_CELLS_MAX + 1];
	struct kl_ui *ui;
	uint32_t *pixels;
	uint32_t *whole;
	size_t count;
	size_t size;
	size_t i;
	int differ;
	int error;
	int lost;

	/* The pixels, a copy of them, a canvas at the scale, and an input state and a view of its own. */
	size = (size_t)TEST_SCALED_WIDTH * TEST_SCALED_HEIGHT * sizeof(pixels[0]);
	pixels = malloc(size);
	whole = malloc(size);
	ui = kl_ui_create();
	if (pixels == NULL || whole == NULL || ui == NULL) {
		test_expect("scaled-memory", 0);
		return;
	}
	error = kl_canvas_init(&canvas, pixels, TEST_SCALED_WIDTH, TEST_SCALED_WIDTH, TEST_SCALED_HEIGHT);
	if (error == 0)
		error = cal_view_init(&view, today, test_now);
	if (error != 0) {
		test_expect("scaled-open", 0);
		return;
	}
	kl_canvas_set_scale(&canvas, TEST_SCALE);
	scaled = *style;
	scaled.canvas = &canvas;

	/* The whole frame, and the parts of it drawn alone: the cells, then the card of the day chosen. */
	test_frame(&view, ui, &scaled);
	test_frame(&view, ui, &scaled);
	memcpy(whole, pixels, size);
	count = view.cell_count;
	for (i = 0; i < count; i++)
		parts[i] = view.cells[i].rect;
	parts[count] = view.day_card;
	count++;

	/* Each part drawn again, the rest keeping its pixels. */
	lost = 0;
	for (i = 0; i < count; i++) {
		kl_canvas_clip_push(&canvas, &parts[i]);
		test_frame(&view, ui, &scaled);
		kl_canvas_clip_pop(&canvas);
		differ = memcmp(whole, pixels, size);
		if (differ == 0)
			continue;

		/* The part lost something: told, and the frame put back for the next. */
		printf("scaled part %zu of %zu at %d,%d differs\n", i + 1U, count, parts[i].x, parts[i].y);
		memcpy(pixels, whole, size);
		lost++;
	}
	test_expect("scaled-parts", lost == 0 && count > 7U);

	/* Everything goes. */
	cal_view_release(&view);
	kl_ui_destroy(ui);
	kl_canvas_release(&canvas);
	free(pixels);
	free(whole);
}

/*
 * Draws the months, the editor of a new event, the week and the day in a
 * language, and checks that no text of the program is cut in them.
 */
static void
test_language(
	const struct kl_style *style,
	const struct cal_date *today,
	const char *prefix,
	const char *language)
{
	struct cal_view view;
	struct kl_ui *ui;
	char name[64];
	int error;

	/* The catalog of the language, and a view and an input state of its own. */
	ui = kl_ui_create();
	if (ui == NULL) {
		test_expect("language-ui", 0);
		return;
	}
	error = kl_tr_open_directory("userland/desktop/locale", "calendar", language);
	if (error == 0)
		error = cal_view_init(&view, today, test_now);
	if (error != 0) {
		printf("FAIL %s-open error=%d\n", language, error);
		test_failures++;
		kl_tr_close();
		kl_ui_destroy(ui);
		return;
	}
	test_cuts = 0;
	test_watch_cuts = 1;

	/* The months. */
	test_now += 1000000U;
	test_frame(&view, ui, style);
	test_frame(&view, ui, style);
	(void)snprintf(name, sizeof(name), "%s-month", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);

	/* A new event's editor. */
	test_click(&view, ui, style, TEST_BLANK_X, TEST_BLANK_Y);
	test_now += 1000000U;
	test_frame(&view, ui, style);
	(void)snprintf(name, sizeof(name), "%s-editor", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);
	(void)snprintf(name, sizeof(name), "%s-new", language);
	test_expect(name, view.editing);
	cal_view_key(&view, KL_KEY_ESC, 0U, test_now);

	/* The week and the day. */
	view.mode = CAL_MODE_WEEK;
	test_now += 1000000U;
	test_frame(&view, ui, style);
	test_frame(&view, ui, style);
	(void)snprintf(name, sizeof(name), "%s-week", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);
	view.mode = CAL_MODE_DAY;
	test_now += 1000000U;
	test_frame(&view, ui, style);
	test_frame(&view, ui, style);
	(void)snprintf(name, sizeof(name), "%s-day", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);

	/* Nothing of the program's was cut. */
	test_watch_cuts = 0;
	(void)snprintf(name, sizeof(name), "%s-fits", language);
	test_expect(name, test_cuts == 0);

	/* English again. */
	cal_view_release(&view);
	kl_ui_destroy(ui);
	kl_tr_close();
	test_log_length = 0;
	test_log[0] = '\0';
}

/* Notes a text wider than its place while a language is drawn, unless it holds a title the person wrote. */
static void
test_cut(
	struct kl_text *text,
	const char *string,
	unsigned pixels,
	int bold,
	int width)
{
	const char *found;
	size_t count;
	size_t i;
	int whole;

	/* Watched only while a language is drawn. */
	if (!test_watch_cuts)
		return;

	/* One that fits is whole. */
	whole = kl_text_width(text, string, strlen(string), pixels, bold);
	if (whole <= width)
		return;

	/* An event's or a memo's title may be cut where it is shown, with or without its time. */
	found = strstr(string, "New Work Event");
	if (found == NULL)
		found = strstr(string, "Ideas for the weekend");
	count = sizeof(data_events) / sizeof(data_events[0]);
	for (i = 0; i < count && found == NULL; i++)
		found = strstr(string, data_events[i].title);
	if (found != NULL)
		return;

	/* A text of the program that does not fit. */
	printf("  cut \"%s\" %d over %d\n", string, whole, width);
	test_cuts++;
}

/* Draws the window ever shorter over a day with nothing: its line stays inside the card, until the card goes. */
static void
test_day_card(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style)
{
	struct cal_date kept;
	unsigned shown;
	unsigned hidden;
	unsigned outside;
	int height;

	kept = view->selected;
	view->selected.year += 3;
	shown = 0U;
	hidden = 0U;
	outside = 0U;
	for (height = TEST_SHORT_HEIGHT; height > TEST_SHORT_HEIGHT - 120; height--) {
		test_nothing_count = 0U;
		kl_ui_begin(ui, test_now);
		cal_view_draw(view, ui, style, TEST_WIDTH, height, test_now);
		(void)kl_ui_end(ui, test_now);
		if (test_nothing_count == 0U) {
			hidden++;
			continue;
		}

		/* The letters reach about a third of their size under the baseline. */
		shown++;
		if (test_nothing_baseline + 4 > view->day_card.y + view->day_card.height)
			outside++;
	}

	view->selected = kept;
	printf("  day card: shown %u hidden %u outside %u\n", shown, hidden, outside);
	test_expect("day-card-shown", shown != 0U && hidden != 0U);
	test_expect("day-card-inside", outside == 0U);
}

/* kl_text_draw, watched for the line of a day with nothing. */
int
__wrap_kl_text_draw(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	int drawn;

	if (strcmp(string, "Nothing on this day.") == 0) {
		test_nothing_baseline = baseline;
		test_nothing_count++;
	}

	drawn = __real_kl_text_draw(text, canvas, x, baseline, string, length, pixels, bold, color);
	return drawn;
}

/* kl_text_draw_fit, watched. */
int
__wrap_kl_text_draw_fit(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	unsigned pixels,
	int bold,
	int width,
	kl_color color)
{
	int drawn;

	test_cut(text, string, pixels, bold, width);
	drawn = __real_kl_text_draw_fit(text, canvas, x, baseline, string, pixels, bold, width, color);

	/* The long title of an account's event: how far it reaches and whether it was cut. */
	if (strcmp(string, TEST_LONG_TITLE) == 0) {
		if (x + width > test_long_right)
			test_long_right = x + width;
		if (kl_text_width(text, string, strlen(string), pixels, bold) > width)
			test_long_cut = 1;
	}

	/* The width drawn. */
	return drawn;
}

/* kl_text_fit, watched. */
size_t
__wrap_kl_text_fit(
	struct kl_text *text,
	const char *string,
	unsigned pixels,
	int bold,
	int width,
	char *out,
	size_t size)
{
	size_t length;

	test_cut(text, string, pixels, bold, width);
	length = __real_kl_text_fit(text, string, pixels, bold, width, out, size);

	/* The bytes kept. */
	return length;
}

/*
 * Opens Calendar's store in a folder and keeps the test data's events in
 * it, placed from today (a day past its month's end is left out).
 * Returns 0 or an errno value.
 */
static int
test_calendar_data_load(
	const char *folder,
	const struct cal_date *today)
{
	const struct cal_event *event;
	struct cal_item item;
	size_t index;
	long kept;
	int length;
	int hour;
	int minute;
	int error;

	/* The store. */
	error = cal_store_open(folder);
	if (error != 0)
		return error;

	/* Each event. */
	for (index = 0; index < sizeof(data_events) / sizeof(data_events[0]); index++) {
		event = &data_events[index];

		/* Its day: today's month moved by its own, on its day (today's when 0). */
		memset(&item, 0, sizeof(item));
		item.date = *today;
		item.date.day = 1;
		cal_add_months(&item.date, event->month_offset);
		item.date.day = event->day;
		if (event->day == 0 && event->month_offset == 0)
			item.date.day = today->day;
		length = cal_days_in_month(item.date.year, item.date.month);
		if (item.date.day > length)
			continue;

		/* Its calendar, title and time (an hour long; all day without one). */
		item.list = event->list;
		(void)snprintf(item.title, sizeof(item.title), "%s", event->title);
		item.all_day = 1;
		if (event->time != NULL && sscanf(event->time, "%d:%d", &hour, &minute) == 2) {
			item.all_day = 0;
			item.start = hour * 60 + minute;
			item.end = item.start + 60;
		}

		/* Kept. */
		error = cal_store_save_event(-1, &item, &kept);
		if (error != 0)
			return error;
	}

	/* The application's memo. */
	error = cal_store_set_memo("Ideas for the weekend:\n- walk along the river\n- call Grandma\n- film for the camera");
	if (error != 0)
		return error;

	/* Succeeded: the store has the test data. */
	return 0;
}

/* Writes a calendar file of one event into the Work folder. */
static void
test_put(
	const char *folder,
	const char *name,
	const char *lines)
{
	char path[1024];
	FILE *file;

	(void)snprintf(path, sizeof(path), "%s/Work/%s.ics", folder, name);
	file = fopen(path, "w");
	if (file == NULL) {
		test_expect("put", 0);
		return;
	}
	fprintf(file, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//EN\r\nBEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20260101T000000Z\r\n%sEND:VEVENT\r\nEND:VCALENDAR\r\n", name, lines);
	fclose(file);
}

/*
 * Reads the accounts' events of the case and makes a part of them: on the
 * 7th one without a mark, one waiting, one refused and an invitation not
 * answered; on the 6th one; on the 13th and 14th the marks again, one with a
 * long title.
 */
static struct cal_part *
test_account_part(
	struct ce_ics **ics)
{
	static const char body[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:a1\r\nSUMMARY:Plain\r\nDTSTART:20261007T090000\r\nDTEND:20261007T100000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:a2\r\nSUMMARY:Waiting\r\nDTSTART:20261007T100000\r\nDTEND:20261007T110000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:a3\r\nSUMMARY:Refused\r\nDTSTART:20261007T110000\r\nDTEND:20261007T120000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:a4\r\nSUMMARY:Invite\r\nDTSTART:20261007T120000\r\nDTEND:20261007T130000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:a5\r\nSUMMARY:Tuesday\r\nDTSTART:20261006T090000\r\nDTEND:20261006T100000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:a6\r\nSUMMARY:Both\r\nDTSTART:20261013T090000\r\nDTEND:20261013T100000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:a7\r\nSUMMARY:Invite\r\nDTSTART:20261013T100000\r\nDTEND:20261013T110000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:a8\r\nSUMMARY:" TEST_LONG_TITLE "\r\nDTSTART:20261014T090000\r\nDTEND:20261014T100000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:a9\r\nSUMMARY:Refused\r\nDTSTART:20261014T100000\r\nDTEND:20261014T110000\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	struct cal_calendar calendars[2];
	struct cal_joined events[16];
	struct ce_group **groups;
	struct ce_event *master;
	struct cal_part *part;
	struct cal_days days;
	size_t count;
	size_t at;
	int error;

	error = ce_ics_read(body, strlen(body), ics);
	if (error == 0)
		error = ce_ics_groups(*ics, &groups, &count);
	if (error != 0 || count > 16U)
		return NULL;

	/* Two calendars of one account, blue and orange. */
	memset(calendars, 0, sizeof(calendars));
	(void)snprintf(calendars[0].key, sizeof(calendars[0].key), "A1/c1");
	(void)snprintf(calendars[0].name, sizeof(calendars[0].name), "Office");
	calendars[0].color = KL_RGB(0x3b82f6);
	calendars[0].shown = 1;
	(void)snprintf(calendars[1].key, sizeof(calendars[1].key), "A1/c2");
	(void)snprintf(calendars[1].name, sizeof(calendars[1].name), "Team");
	calendars[1].color = KL_RGB(0xf97316);
	calendars[1].shown = 1;

	/* Each event's marks by its title. */
	for (at = 0; at < count; at++) {
		master = groups[at]->master;
		events[at].group = groups[at];
		events[at].calendar = (unsigned)(at % 2U);
		events[at].marks = 0;
		if (strcmp(master->title, "Waiting") == 0 || strcmp(master->title, TEST_LONG_TITLE) == 0)
			events[at].marks = CAL_TURN_WAITING;
		if (strcmp(master->title, "Refused") == 0)
			events[at].marks = CAL_TURN_REFUSED;
		if (strcmp(master->title, "Both") == 0)
			events[at].marks = CAL_TURN_WAITING | CAL_TURN_REFUSED;
		if (strcmp(master->title, "Invite") == 0) {
			master->can |= CE_CAN_ANSWER;
			master->answer = CE_ANSWER_NONE;
		}
	}

	/* October and November 2026. */
	memset(&days, 0, sizeof(days));
	days.from.year = 2026;
	days.from.month = 9;
	days.from.day = 1;
	days.to.year = 2026;
	days.to.month = 12;
	days.to.day = 1;
	days.today.year = 2026;
	days.today.month = 10;
	days.today.day = 5;
	part = cal_part_make(&days, calendars, 2, events, count);
	ce_groups_free(groups, count);

	return part;
}

/*
 * Draws the accounts' events with their marks in the months, the week and the
 * card of the day chosen, light and dark, at 100 % and 125 %, and clicks on
 * them: the day is chosen and no editor opens.
 */
static void
test_accounts(
	const struct kl_style *style,
	const struct cal_date *today,
	const char *prefix,
	const char *folder)
{
	struct cal_view view;
	struct kl_canvas canvas;
	struct kl_style scaled;
	struct kl_ui *ui;
	struct ce_ics *ics;
	struct cal_part *part;
	struct cal_date chosen;
	uint32_t *pixels;
	char root[1024];
	int cell_x;
	int cell_y;
	int row_y;
	int error;

	/* A store of its own with one local event among the account's. */
	(void)snprintf(root, sizeof(root), "%s-account", folder);
	test_expect("account-store", cal_store_open(root) == 0);
	test_put(root, "lunch", "SUMMARY:Lunch\r\nDTSTART:20261007T130000\r\nDTEND:20261007T140000\r\n");
	test_expect("account-reopen", cal_store_open(root) == 0);
	ics = NULL;
	part = test_account_part(&ics);
	test_expect("account-part", part != NULL);
	cal_model_join(part);
	ui = kl_ui_create();
	error = cal_view_init(&view, today, test_now);
	if (ui == NULL || error != 0) {
		test_expect("account-view", 0);
		return;
	}
	view.reduce_motion = 1;
	chosen = *today;
	chosen.day = 7;
	cal_view_select(&view, &chosen, test_now);

	/* The months, the marks and the long title cut before its mark. */
	test_long_right = 0;
	test_long_cut = 0;
	test_now += 1000000U;
	test_frame(&view, ui, style);
	test_frame(&view, ui, style);
	(void)test_save(&view, style->canvas, prefix, "account-month", 0);
	cell_x = TEST_GRID_X + 3 * TEST_COLUMN;
	test_expect("account-title-cut", test_long_cut != 0 && test_long_right <= cell_x + TEST_COLUMN - 16);

	/* A double click on the account's pill on the 13th chooses the day and opens nothing. */
	test_log_length = 0;
	test_log[0] = '\0';
	cell_x = TEST_GRID_X + 2 * TEST_COLUMN + 49;
	cell_y = TEST_GRID_Y + 52 + 2 * TEST_ROW + 39;
	test_double(&view, ui, style, cell_x, cell_y, 0);
	test_has("account-month-day", "SELECT date=2026-10-13");
	test_absent("account-month-closed", "EDIT open");

	/* The card of the day chosen: an account's row opens nothing, the store's row opens. */
	cal_view_select(&view, &chosen, test_now);
	test_now += 1000000U;
	test_frame(&view, ui, style);
	row_y = view.day_card.y + 88 + 14 - 6;
	test_log_length = 0;
	test_log[0] = '\0';
	test_click(&view, ui, style, view.day_card.x + 60, row_y);
	test_absent("account-card-closed", "EDIT open");
	test_click(&view, ui, style, view.day_card.x + 60, row_y + 4 * 20);
	test_check("account-card-local", "EDIT open index=");
	test_click(&view, ui, style, TEST_CANCEL_X, TEST_SAVE_Y);
	test_check("account-card-cancel", "EDIT cancel");

	/* The week: the 6th's row chooses the 6th and opens nothing. */
	test_now += 1000000U;
	test_click(&view, ui, style, 596, 30);
	test_check("account-week", "MODE Week");
	test_frame(&view, ui, style);
	(void)test_save(&view, style->canvas, prefix, "account-week", 0);
	test_click(&view, ui, style, TEST_LIST_X + 2 * TEST_WEEK_COLUMN + 50, TEST_LIST_Y + 55);
	test_has("account-week-day", "SELECT date=2026-10-06");
	test_absent("account-week-closed", "EDIT open");

	/* Dark: the week and the months with the 7th chosen. */
	test_appearance = KL_APPEARANCE_DARK;
	keiui_theme_set(KL_APPEARANCE_DARK, 0);
	cal_view_select(&view, &chosen, test_now);
	test_now += 1000000U;
	test_frame(&view, ui, style);
	test_frame(&view, ui, style);
	(void)test_save(&view, style->canvas, prefix, "account-week-dark", 0);
	test_click(&view, ui, style, 533, 30);
	test_now += 1000000U;
	test_frame(&view, ui, style);
	test_frame(&view, ui, style);
	(void)test_save(&view, style->canvas, prefix, "account-month-dark", 0);

	/* At 125 %: the months and the week, dark and light. */
	pixels = malloc((size_t)TEST_SCALED_WIDTH * TEST_SCALED_HEIGHT * sizeof(pixels[0]));
	error = -1;
	if (pixels != NULL)
		error = kl_canvas_init(&canvas, pixels, TEST_SCALED_WIDTH, TEST_SCALED_WIDTH, TEST_SCALED_HEIGHT);
	test_expect("account-scaled", error == 0);
	if (error == 0) {
		kl_canvas_set_scale(&canvas, TEST_SCALE);
		scaled = *style;
		scaled.canvas = &canvas;
		test_now += 1000000U;
		test_frame(&view, ui, &scaled);
		test_frame(&view, ui, &scaled);
		(void)test_save(&view, &canvas, prefix, "account-month-dark-125", 0);
		test_appearance = KL_APPEARANCE_LIGHT;
		keiui_theme_set(KL_APPEARANCE_LIGHT, 0);
		test_frame(&view, ui, &scaled);
		(void)test_save(&view, &canvas, prefix, "account-month-125", 0);
		test_click(&view, ui, &scaled, 596, 30);
		test_frame(&view, ui, &scaled);
		(void)test_save(&view, &canvas, prefix, "account-week-125", 0);
		kl_canvas_release(&canvas);
	}
	test_appearance = KL_APPEARANCE_LIGHT;
	keiui_theme_set(KL_APPEARANCE_LIGHT, 0);
	free(pixels);
	cal_view_release(&view);
	kl_ui_destroy(ui);
	cal_model_join(NULL);
	ce_ics_free(ics);
	test_log_length = 0;
	test_log[0] = '\0';
}

/*
 * A part with the sidebar's calendars: of one account or two, a made event of
 * each of the first five on the 8th, the fifth calendar hidden.
 */
static struct cal_part *
test_sidebar_part(
	size_t count,
	struct ce_ics **ics)
{
	static const char *const names[] = { "Office", "Sales team", "Holidays", "Aki", "Yoga class" };
	static const uint32_t colors[] = { 0x0f766eU, 0x8b5cf6U, 0x64748bU, 0xea580cU, 0xef4444U };
	static const char body[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:s1\r\nSUMMARY:One\r\nDTSTART:20261008T090000\r\nDTEND:20261008T100000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:s2\r\nSUMMARY:Two\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:s3\r\nSUMMARY:Three\r\nDTSTART:20261008T110000\r\nDTEND:20261008T120000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:s4\r\nSUMMARY:Four\r\nDTSTART:20261008T120000\r\nDTEND:20261008T130000\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:s5\r\nSUMMARY:Five\r\nDTSTART:20261008T130000\r\nDTEND:20261008T140000\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	struct cal_calendar calendars[64];
	struct cal_joined events[5];
	struct ce_group **groups;
	struct cal_part *part;
	struct cal_days days;
	size_t group_count;
	size_t at;
	int error;

	error = ce_ics_read(body, strlen(body), ics);
	if (error == 0)
		error = ce_ics_groups(*ics, &groups, &group_count);
	if (error != 0 || group_count != 5U || count > 64U)
		return NULL;

	/* The calendars: the first three of one account, the next two of another. */
	memset(calendars, 0, sizeof(calendars));
	for (at = 0; at < count; at++) {
		if (count <= 5U && at >= 3U)
			(void)snprintf(calendars[at].key, sizeof(calendars[at].key), "B1/c%zu", at - 3U);
		else
			(void)snprintf(calendars[at].key, sizeof(calendars[at].key), "A1/c%zu", at);
		(void)snprintf(calendars[at].name, sizeof(calendars[at].name), "%s", names[at % 5U]);
		calendars[at].color = KL_RGB(colors[at % 5U]);
		calendars[at].shown = at != 4U;
	}
	for (at = 0; at < 5U; at++) {
		events[at].group = groups[at];
		events[at].calendar = (unsigned)(at % count);
		events[at].marks = 0;
	}

	/* October and November 2026. */
	memset(&days, 0, sizeof(days));
	days.from.year = 2026;
	days.from.month = 9;
	days.from.day = 1;
	days.to.year = 2026;
	days.to.month = 12;
	days.to.day = 1;
	days.today.year = 2026;
	days.today.month = 10;
	days.today.day = 5;
	part = cal_part_make(&days, calendars, count, events, 5U);
	ce_groups_free(groups, group_count);

	return part;
}

/* Gives the view the two accounts of the pictures, the first with a mark. */
static void
test_sidebar_accounts(
	struct cal_view *view,
	struct cal_account *accounts,
	unsigned mark)
{
	int error;

	accounts[0].mark = mark;
	accounts[0].refused = 0;
	if (mark == CAL_ACCOUNT_REFUSED)
		accounts[0].refused = 3U;
	error = cal_view_accounts(view, accounts, 2U);
	test_expect("sidebar-accounts", error == 0);
}

/* One frame of the view in a window of a size, and once more when the view asks. */
static void
test_sidebar_frame(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height)
{
	view->again = 0;
	kl_ui_begin(ui, test_now);
	cal_view_draw(view, ui, style, width, height, test_now);
	(void)kl_ui_end(ui, test_now);
	if (!view->again)
		return;
	view->again = 0;
	kl_ui_begin(ui, test_now);
	cal_view_draw(view, ui, style, width, height, test_now);
	(void)kl_ui_end(ui, test_now);
}

/* A click at a point of the 1280 by 800 window. */
static void
test_sidebar_click(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int x,
	int y)
{
	test_now += 1000000U;
	(void)kl_ui_pointer_motion(ui, (double)x, (double)y);
	(void)kl_ui_pointer_button(ui, 1, test_now);
	(void)kl_ui_pointer_button(ui, 0, test_now + 50000U);
	test_sidebar_frame(view, ui, style, TEST_WIDTH, TEST_HEIGHT);
}

/* Writes a picture of the sidebar with the two accounts, in a language and a window of a size at a scale; nothing of the program's is cut in another language. */
static void
test_sidebar_picture(
	const struct cal_date *today,
	const struct kl_style *style,
	const char *prefix,
	const char *name,
	const char *language,
	int width,
	int height,
	unsigned scale)
{
	struct cal_account accounts[2];
	struct cal_view view;
	struct kl_canvas canvas;
	struct kl_style sized;
	struct kl_ui *ui;
	uint32_t *pixels;
	int pixel_width;
	int pixel_height;
	int error;

	pixel_width = width * (int)scale / 96;
	pixel_height = height * (int)scale / 96;
	pixels = malloc((size_t)pixel_width * (size_t)pixel_height * sizeof(pixels[0]));
	ui = kl_ui_create();
	error = -1;
	if (pixels != NULL && ui != NULL)
		error = kl_canvas_init(&canvas, pixels, pixel_width, pixel_width, pixel_height);
	if (error == 0 && scale != 96U)
		kl_canvas_set_scale(&canvas, scale);
	if (error == 0 && language != NULL)
		error = kl_tr_open_directory("userland/desktop/locale", "calendar", language);
	if (error == 0)
		error = cal_view_init(&view, today, test_now);
	test_expect(name, error == 0);
	if (error != 0)
		return;
	sized = *style;
	sized.canvas = &canvas;
	memset(accounts, 0, sizeof(accounts));
	(void)snprintf(accounts[0].id, sizeof(accounts[0].id), "A1");
	(void)snprintf(accounts[0].address, sizeof(accounts[0].address), "aki@example.com");
	accounts[0].first = CAL_LOCAL_MAX;
	accounts[0].count = 3U;
	(void)snprintf(accounts[1].id, sizeof(accounts[1].id), "B1");
	(void)snprintf(accounts[1].address, sizeof(accounts[1].address), "aki.m@example.net");
	accounts[1].first = CAL_LOCAL_MAX + 3U;
	accounts[1].count = 2U;
	test_sidebar_accounts(&view, accounts, CAL_ACCOUNT_SYNCING);
	test_cuts = 0;
	test_watch_cuts = language != NULL;
	test_now += 1000000U;
	test_sidebar_frame(&view, ui, &sized, width, height);
	test_sidebar_frame(&view, ui, &sized, width, height);
	(void)test_save(&view, &canvas, prefix, name, 0);
	test_watch_cuts = 0;
	test_expect(name, test_cuts == 0);
	cal_view_release(&view);
	kl_ui_destroy(ui);
	kl_canvas_release(&canvas);
	free(pixels);
	if (language != NULL)
		kl_tr_close();
}

/*
 * The accounts' calendars in the sidebar: a click shows and hides one, many
 * scroll under the places, the marks of the headings, no account, and the
 * line under the days' names.
 */
static void
test_sidebar(
	const struct kl_style *style,
	const struct cal_date *today,
	const char *prefix,
	const char *folder)
{
	static const char *const marks[] = { "calm", "syncing", "offline", "missing", "refused", "trouble" };
	static char long_address[321];
	struct cal_account accounts[2];
	struct cal_choice choice;
	struct cal_view view;
	struct cal_turn turns[16];
	struct cal_date eighth;
	struct kl_ui *ui;
	struct ce_ics *ics;
	struct cal_part *part;
	uint32_t *short_mark;
	uint32_t *pixels;
	const struct cal_calendar *calendars;
	char root[1024];
	char name[64];
	size_t calendar_count;
	size_t before;
	size_t after;
	size_t at;
	int width;
	int same;
	int taken;
	int error;
	int row;
	int x;
	int y;

	/* A store of its own, and the accounts' part. */
	(void)snprintf(root, sizeof(root), "%s-sidebar", folder);
	test_expect("sidebar-store", cal_store_open(root) == 0);
	ics = NULL;
	part = test_sidebar_part(5U, &ics);
	test_expect("sidebar-part", part != NULL);
	cal_model_join(part);

	/* N1: the two accounts in English and Japanese, in two sizes of window. */
	test_sidebar_picture(today, style, prefix, "sidebar-en", NULL, TEST_WIDTH, TEST_HEIGHT, 96U);
	test_sidebar_picture(today, style, prefix, "sidebar-en-small", NULL, 1024, 640, 96U);
	test_sidebar_picture(today, style, prefix, "sidebar-ja", "ja", TEST_WIDTH, TEST_HEIGHT, 96U);
	test_sidebar_picture(today, style, prefix, "sidebar-ja-small", "ja", 1024, 640, 96U);
	test_sidebar_picture(today, style, prefix, "sidebar-ja-125", "ja", TEST_WIDTH, TEST_HEIGHT, TEST_SCALE);
	test_appearance = KL_APPEARANCE_DARK;
	keiui_theme_set(KL_APPEARANCE_DARK, 0);
	test_sidebar_picture(today, style, prefix, "sidebar-ja-dark", "ja", TEST_WIDTH, TEST_HEIGHT, 96U);
	test_sidebar_picture(today, style, prefix, "sidebar-en-dark-125", NULL, 1024, 640, TEST_SCALE);
	test_appearance = KL_APPEARANCE_LIGHT;
	keiui_theme_set(KL_APPEARANCE_LIGHT, 0);

	ui = kl_ui_create();
	error = cal_view_init(&view, today, test_now);
	if (ui == NULL || error != 0) {
		test_expect("sidebar-view", 0);
		return;
	}
	memset(accounts, 0, sizeof(accounts));
	(void)snprintf(accounts[0].id, sizeof(accounts[0].id), "A1");
	(void)snprintf(accounts[0].address, sizeof(accounts[0].address), "aki@example.com");
	accounts[0].first = CAL_LOCAL_MAX;
	accounts[0].count = 3U;
	(void)snprintf(accounts[1].id, sizeof(accounts[1].id), "B1");
	(void)snprintf(accounts[1].address, sizeof(accounts[1].address), "aki.m@example.net");
	accounts[1].first = CAL_LOCAL_MAX + 3U;
	accounts[1].count = 2U;
	test_sidebar_accounts(&view, accounts, CAL_ACCOUNT_CALM);
	test_log_length = 0;
	test_log[0] = '\0';
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);

	/* N2: the first account calendar's row hides it from the month and tells the window; a second click shows it. */
	eighth = *today;
	eighth.day = 8;
	before = cal_picture_day(cal_model_take(), &eighth, turns, 16, NULL);
	test_sidebar_click(&view, ui, style, 60, 294 + 16);
	after = cal_picture_day(cal_model_take(), &eighth, turns, 16, NULL);
	test_expect("sidebar-hide", after + 1U == before);
	taken = cal_view_take_choice(&view, &choice);
	test_expect("sidebar-hide-choice", taken == 1 && strcmp(choice.key, "A1/c0") == 0 && choice.shown == 0);
	test_sidebar_click(&view, ui, style, 60, 294 + 16);
	after = cal_picture_day(cal_model_take(), &eighth, turns, 16, NULL);
	test_expect("sidebar-show", after == before);
	taken = cal_view_take_choice(&view, &choice);
	test_expect("sidebar-show-choice", taken == 1 && choice.shown == 1);
	taken = cal_view_take_choice(&view, &choice);
	test_expect("sidebar-one-choice", taken == 0);
	test_has("sidebar-hide-log", "LIST calendar=64 shown=0");

	/* A local row keeps its choice too. */
	test_sidebar_click(&view, ui, style, 60, 128 + 16);
	taken = cal_view_take_choice(&view, &choice);
	test_expect("sidebar-local-choice", taken == 1 && strcmp(choice.key, "local/Work") == 0 && choice.shown == 0);
	/* An event kept on the hidden calendar shows it again, and that choice is kept too. */
	test_now += 2000000U;
	(void)kl_ui_pointer_motion(ui, 1048.0, 160.0);
	(void)kl_ui_pointer_button(ui, 1, test_now);
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	(void)kl_ui_pointer_motion(ui, TEST_GRID_X + 4 * TEST_COLUMN + 49, TEST_GRID_Y + 52 + 3 * TEST_ROW + 52);
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	(void)kl_ui_pointer_button(ui, 0, test_now + 20000U);
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	taken = cal_view_take_choice(&view, &choice);
	test_expect("sidebar-drop-shows", taken == 1 && strcmp(choice.key, "local/Work") == 0 && choice.shown == 1);
	test_expect("sidebar-drop-unhidden", (view.hidden & (1U << CAL_WORK)) == 0U);
	test_sidebar_click(&view, ui, style, TEST_CANCEL_X, TEST_SAVE_Y);
	cal_view_hide(&view, CAL_WORK, 1);
	test_expect("sidebar-local-hide", (view.hidden & (1U << CAL_WORK)) != 0U);
	cal_view_hide(&view, CAL_WORK, 0);
	test_expect("sidebar-local-show", (view.hidden & (1U << CAL_WORK)) == 0U);

	/* N4: each mark beside the first heading; "!" asks for Settings or for the page of changes. */
	for (at = 0; at < 6U; at++) {
		test_sidebar_accounts(&view, accounts, (unsigned)at);
		view.notice[0] = '\0';
		view.ask = 0U;
		test_now += 1000000U;
		test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
		(void)snprintf(name, sizeof(name), "sidebar-mark-%s", marks[at]);
		(void)test_save(&view, style->canvas, prefix, name, 0);
		test_sidebar_click(&view, ui, style, 212 - 8 - 14, 264 + 15);
		if (at == CAL_ACCOUNT_TROUBLE)
			test_expect("sidebar-trouble", view.ask == CAL_ACTION_ACCOUNTS);
		else if (at == CAL_ACCOUNT_REFUSED)
			test_expect("sidebar-refused", view.ask == 0U && view.notice[0] == '\0' && view.sheet.wanted == 1 &&
				    strcmp(view.sheet.wanted_account, view.accounts[0].id) == 0);
		else
			test_expect(name, view.ask == 0U && view.notice[0] == '\0');
	}

	/* A long address is cut before the mark: the mark's pixels are those beside a short one. */
	test_sidebar_accounts(&view, accounts, CAL_ACCOUNT_TROUBLE);
	view.ask = 0U;
	view.notice[0] = '\0';
	(void)kl_ui_pointer_motion(ui, 600.0, 600.0);
	test_now += 1000000U;
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	pixels = style->canvas->pixels;
	width = style->canvas->width;
	short_mark = calloc(24U * 30U, sizeof(short_mark[0]));
	test_expect("sidebar-mark-memory", short_mark != NULL);
	if (short_mark == NULL)
		return;
	for (y = 0; y < 30; y++) {
		for (x = 0; x < 24; x++)
			short_mark[y * 24 + x] = pixels[(264 + y) * width + 180 + x];
	}
	memset(long_address, 'a', 300U);
	(void)snprintf(long_address + 300, sizeof(long_address) - 300U, "@example.com");
	(void)snprintf(accounts[0].address, sizeof(accounts[0].address), "%s", long_address);
	test_sidebar_accounts(&view, accounts, CAL_ACCOUNT_TROUBLE);
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	(void)test_save(&view, style->canvas, prefix, "sidebar-long", 0);
	same = 1;
	for (y = 0; y < 30; y++) {
		for (x = 0; x < 24; x++) {
			if (short_mark[y * 24 + x] != pixels[(264 + y) * width + 180 + x])
				same = 0;
		}
	}
	test_expect("sidebar-long-cut", same);
	free(short_mark);
	(void)snprintf(accounts[0].address, sizeof(accounts[0].address), "aki@example.com");

	/* N5: no account: the local calendars and the row that adds one, where they were. */
	error = cal_view_accounts(&view, NULL, 0U);
	test_expect("sidebar-none", error == 0);
	view.ask = 0U;
	test_now += 1000000U;
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	(void)test_save(&view, style->canvas, prefix, "sidebar-none", 0);
	test_sidebar_click(&view, ui, style, 60, 264 + 16);
	test_expect("sidebar-add", view.ask == CAL_ACTION_ACCOUNTS);

	/* N6: the line under the days' names takes its height, and gives it back. */
	view.ask = 0U;
	(void)kl_ui_pointer_motion(ui, 600.0, 600.0);
	test_now += 2000000U;
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	short_mark = calloc((size_t)TEST_WIDTH * TEST_HEIGHT, sizeof(short_mark[0]));
	test_expect("sidebar-note-memory", short_mark != NULL);
	if (short_mark == NULL)
		return;
	memcpy(short_mark, pixels, (size_t)TEST_WIDTH * TEST_HEIGHT * sizeof(short_mark[0]));
	row = view.cells[0].rect.y;
	width = view.cells[0].rect.height;
	cal_view_range_note(&view, "Office: events before October 2026 are not kept here.");
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	(void)test_save(&view, style->canvas, prefix, "sidebar-note", 0);
	test_expect("sidebar-note-moves", view.cells[0].rect.y == row + 22 && view.cells[0].rect.height == width);
	cal_view_range_note(&view, "");
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	same = memcmp(short_mark, pixels, (size_t)TEST_WIDTH * TEST_HEIGHT * sizeof(short_mark[0]));
	test_expect("sidebar-note-gone", same == 0);
	free(short_mark);

	/* N3: forty calendars scroll under the places, to the end. */
	cal_model_join(NULL);
	ce_ics_free(ics);
	ics = NULL;
	part = test_sidebar_part(40U, &ics);
	test_expect("sidebar-many-part", part != NULL);
	cal_model_join(part);
	accounts[0].count = 40U;
	error = cal_view_accounts(&view, accounts, 1U);
	test_expect("sidebar-many", error == 0);
	test_now += 1000000U;
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	(void)kl_ui_pointer_motion(ui, 60.0, 500.0);
	(void)kl_ui_wheel(ui, 0.0, 100000.0, test_now);
	test_now += 2000000U;
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	(void)test_save(&view, style->canvas, prefix, "sidebar-many-end", 0);
	calendars = cal_picture_calendars(cal_model_take(), &calendar_count);
	test_expect("sidebar-many-count", calendars != NULL && calendar_count == CAL_LOCAL_MAX + 40U);
	test_expect("sidebar-many-scrolled", view.side_scroll.y == 894.0);
	test_log_length = 0;
	test_log[0] = '\0';
	test_sidebar_click(&view, ui, style, 60, 264 + 30 + 39 * 34 - 894 + 16);
	taken = cal_view_take_choice(&view, &choice);
	test_expect("sidebar-many-last", taken == 1 && strcmp(choice.key, "A1/c39") == 0 && choice.shown == 0);
	view.ask = 0U;
	test_sidebar_click(&view, ui, style, 60, 264 + 30 + 40 * 34 - 894 + 16);
	test_expect("sidebar-many-add", view.ask == CAL_ACTION_ACCOUNTS);
	cal_view_select(&view, &eighth, test_now);
	test_log_length = 0;
	test_log[0] = '\0';
	test_sidebar_click(&view, ui, style, 60, 65);
	test_has("sidebar-many-today", "SELECT date=2026-10-05");
	taken = cal_view_take_choice(&view, &choice);
	test_expect("sidebar-many-under", taken == 0);
	test_absent("sidebar-no-address", "example.com");

	cal_view_release(&view);
	kl_ui_destroy(ui);
	cal_model_join(NULL);
	ce_ics_free(ics);
	test_log_length = 0;
	test_log[0] = '\0';
}

/*
 * Calendars of folders of their own: listed after the four by name, a click
 * hides one, an event made in one takes the title "New Event", and the
 * editor's page of calendars lists them.
 */
static void
test_folder_calendars(
	const struct kl_style *style,
	const struct cal_date *today,
	const char *prefix,
	const char *folder)
{
	static const char *const names[] = { "Reading", "Music", "Running club of the river" };
	struct cal_choice choice;
	struct cal_data *data;
	struct cal_view view;
	struct kl_ui *ui;
	unsigned lists[CAL_LOCAL_MAX];
	char path[1100];
	size_t at;
	int error;
	int taken;

	for (at = 0; at < 3U; at++) {
		(void)snprintf(path, sizeof(path), "%s/%s", folder, names[at]);
		(void)mkdir(path, 0700);
	}
	data = cal_store_read(folder);
	if (data == NULL || cal_store_adopt(data) != 0) {
		test_expect("folders-read", 0);
		return;
	}
	(void)cal_model_changed();
	test_expect("folders-sorted", cal_lists_sorted(lists) == 7U && strcmp(cal_list_name(lists[4]), "Music") == 0 &&
		    strcmp(cal_list_name(lists[6]), "Running club of the river") == 0);

	ui = kl_ui_create();
	error = cal_view_init(&view, today, test_now);
	if (ui == NULL || error != 0) {
		test_expect("folders-view", 0);
		return;
	}
	test_log_length = 0;
	test_log[0] = '\0';
	test_now += 1000000U;
	test_watch_cuts = 0;
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	(void)test_save(&view, style->canvas, prefix, "folders", 0);

	/* The fifth row is Music: a click hides it and keeps the choice. */
	test_sidebar_click(&view, ui, style, 60, 264 + 16);
	taken = cal_view_take_choice(&view, &choice);
	test_expect("folders-hide", taken == 1 && strcmp(choice.key, "local/Music") == 0 && choice.shown == 0);
	test_expect("folders-hide-bit", (view.hidden & ((uint64_t)1 << lists[4])) != 0U);
	test_has("folders-log", "LIST other shown=0");
	test_absent("folders-no-name", "Music");

	/* A new event in one of them, and the page of calendars. */
	editor_new(&view, lists[5], today);
	test_expect("folders-title", strcmp(view.edit_title.text, "New Event") == 0);
	view.edit_page = 1;
	test_now += 2000000U;
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	test_sidebar_frame(&view, ui, style, TEST_WIDTH, TEST_HEIGHT);
	(void)test_save(&view, style->canvas, prefix, "folders-page", 0);

	cal_view_release(&view);
	kl_ui_destroy(ui);
}

/*
 * The sidebar's menu and name field, on a store of its own: "+" makes a
 * folder, a name taken or empty says so; a row's menu has the rows its
 * calendar takes and works by keys, the pointer and a long press; a folder
 * is renamed with its choices and deleted after asking.
 */
static void
test_menu(
	const struct kl_style *style,
	const struct cal_date *today,
	const char *prefix,
	const char *folder)
{
	static const char *const languages[] = { "ja", "de", "es", "fr", "zh" };
	struct cal_view view;
	struct kl_ui *ui;
	char root[1024];
	size_t at;
	int error;

	(void)snprintf(root, sizeof(root), "%s-menu", folder);
	test_expect("menu-store", cal_store_open(root) == 0);
	(void)cal_model_changed();
	ui = kl_ui_create();
	error = cal_view_init(&view, today, test_now);
	if (ui == NULL || error != 0) {
		test_expect("menu-view", 0);
		return;
	}
	test_log_length = 0;
	test_log[0] = '\0';
	test_now += 1000000U;
	test_watch_cuts = 0;
	test_menu_frame(&view, ui, style, TEST_HEIGHT);

	test_menu_names(&view, ui, style, prefix, root);
	test_menu_rows(&view, ui, style, prefix, root);
	test_menu_presses(&view, ui, style, prefix);
	test_menu_delete(&view, ui, style, prefix, root);
	test_absent("menu-no-name", "Gym");
	test_absent("menu-no-run", "Run");

	cal_view_release(&view);
	kl_ui_destroy(ui);

	/* The menu, the field and the question in each language, nothing of the program's cut. */
	for (at = 0; at < sizeof(languages) / sizeof(languages[0]); at++)
		test_menu_language(style, today, prefix, languages[at], root);
}

/* "+" makes a folder; a name taken, an empty one, Esc and a press elsewhere. */
static void
test_menu_names(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const char *prefix,
	const char *root)
{
	/* "+" opens the field on "New Calendar", all of it selected; "Gym" and Enter make it. */
	test_menu_plus(view, ui, style);
	test_expect("menu-new-field", view->side.naming == CAL_NAMING_NEW && strcmp(view->side.name.text, "New Calendar") == 0 &&
		    view->side.name.anchor == 0U && view->side.name.caret == view->side.name.length &&
		    kl_ui_has_focus(ui, CAL_ID_NAME, 0U));
	(void)test_save(view, style->canvas, prefix, "menu-new", 0);
	test_menu_key(view, ui, style, 34U, KL_MOD_SHIFT);
	test_menu_key(view, ui, style, 21U, 0U);
	test_menu_key(view, ui, style, 50U, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("menu-made", view->side.naming == CAL_NAMING_NONE && test_menu_there(root, "Gym"));
	test_expect("menu-made-shown", test_menu_choice(view, CAL_CHOICE_SHOWN, "local/Gym", 1, 0));
	test_expect("menu-made-quiet", test_menu_choice(view, CAL_CHOICE_QUIET, "local/Gym", 0, 0));
	test_expect("menu-made-color", test_menu_choice(view, CAL_CHOICE_COLOR, "local/Gym", 0, -1));

	/* The first name, kept by Enter. */
	test_menu_plus(view, ui, style);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("menu-made-default", test_menu_there(root, "New Calendar"));
	test_menu_clear(view);

	/* The name of another, whatever its letters' case: the field stays and says so; Esc gives it up. */
	test_menu_plus(view, ui, style);
	test_menu_key(view, ui, style, 34U, 0U);
	test_menu_key(view, ui, style, 21U, 0U);
	test_menu_key(view, ui, style, 50U, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("menu-taken", view->side.naming == CAL_NAMING_NEW && view->side.name_taken && kl_ui_has_focus(ui, CAL_ID_NAME, 0U));
	(void)test_save(view, style->canvas, prefix, "menu-taken", 0);
	test_menu_key(view, ui, style, KL_KEY_ESC, 0U);
	test_expect("menu-taken-esc", view->side.naming == CAL_NAMING_NONE);

	/* An empty name: the field stays, red; a press elsewhere gives it up. */
	test_menu_plus(view, ui, style);
	test_menu_key(view, ui, style, KL_KEY_BACKSPACE, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("menu-empty", view->side.naming == CAL_NAMING_NEW && view->side.name_bad);
	(void)test_save(view, style->canvas, prefix, "menu-empty", 0);
	test_sidebar_click(view, ui, style, TEST_MENU_AWAY_X, TEST_MENU_AWAY_Y);
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	test_expect("menu-empty-away", view->side.naming == CAL_NAMING_NONE && !view->editing);
	test_menu_clear(view);
}

/* The rows of each kind of calendar's menu, and what they do by the keys. */
static void
test_menu_rows(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const char *prefix,
	const char *root)
{
	const struct cal_calendar *calendars;
	struct cal_account account;
	struct cal_part *part;
	struct ce_ics *ics;
	size_t count;
	unsigned gym;
	unsigned run;

	/* The four's rows: eight colors, the own color and the alerts; a folder's also a new name and deleting. */
	test_expect("menu-count-four", test_menu_count(view, ui, style, 144) == 10U);
	test_expect("menu-count-added", test_menu_count(view, ui, style, 280) == 12U);

	/* Work's alerts muted by the keys; its row then shows the mark, and its menu allows them again. */
	(void)test_menu_open(view, ui, style, 144);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("menu-mute", view->side.menu == 0 && (view->quiet & ((uint64_t)1 << CAL_WORK)) != 0U &&
		    test_menu_choice(view, CAL_CHOICE_QUIET, "local/Work", 1, 0));
	(void)test_menu_open(view, ui, style, 144);
	(void)test_save(view, style->canvas, prefix, "menu-muted", 0);
	test_menu_key(view, ui, style, KL_KEY_ESC, 0U);
	test_expect("menu-esc", view->side.menu == 0);

	/* Gym's color: the second; then its own again. */
	gym = test_menu_list("Gym");
	(void)test_menu_open(view, ui, style, 280);
	(void)test_save(view, style->canvas, prefix, "menu-folder", 0);
	test_menu_key(view, ui, style, KL_KEY_DOWN, 0U);
	test_menu_key(view, ui, style, KL_KEY_DOWN, 0U);
	test_menu_key(view, ui, style, KL_KEY_DOWN, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	calendars = cal_picture_calendars(cal_model_take(), &count);
	test_expect("menu-color", calendars[gym].color == KL_RGB(0xef4444) && test_menu_choice(view, CAL_CHOICE_COLOR, "local/Gym", 0, 0xef4444));
	(void)test_menu_open(view, ui, style, 280);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	calendars = cal_picture_calendars(cal_model_take(), &count);
	test_expect("menu-own", calendars[gym].color == cal_list_color(gym) && test_menu_choice(view, CAL_CHOICE_COLOR, "local/Gym", 0, -1));

	/* Gym muted, then renamed to Run: the alerts' choice and the new name go with it. */
	(void)test_menu_open(view, ui, style, 280);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_menu_clear(view);
	(void)test_menu_open(view, ui, style, 280);
	test_menu_key(view, ui, style, KL_KEY_DOWN, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	test_expect("menu-rename-field", view->side.naming == CAL_NAMING_RENAME && strcmp(view->side.name.text, "Gym") == 0 &&
		    kl_ui_has_focus(ui, CAL_ID_NAME, 0U));
	(void)test_save(view, style->canvas, prefix, "menu-rename", 0);
	test_menu_key(view, ui, style, 19U, KL_MOD_SHIFT);
	test_menu_key(view, ui, style, 22U, 0U);
	test_menu_key(view, ui, style, 49U, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	run = test_menu_list("Run");
	test_expect("menu-renamed", test_menu_there(root, "Run") && !test_menu_there(root, "Gym") && run != CAL_LOCAL_MAX &&
		    (view->quiet & ((uint64_t)1 << run)) != 0U && (view->quiet & ((uint64_t)1 << gym)) == 0U);
	test_expect("menu-renamed-choice", view->choice_count == 1U && view->choices[0].kind == CAL_CHOICE_NAME &&
		    strcmp(view->choices[0].key, "local/Run") == 0 && strcmp(view->choices[0].was, "local/Gym") == 0);
	test_menu_clear(view);

	/* An account's calendar: no new name and no deleting; muted in the model. */
	ics = NULL;
	part = test_sidebar_part(2U, &ics);
	cal_model_join(part);
	memset(&account, 0, sizeof(account));
	(void)snprintf(account.id, sizeof(account.id), "A1");
	(void)snprintf(account.address, sizeof(account.address), "aki@example.com");
	account.first = CAL_LOCAL_MAX;
	account.count = 2U;
	(void)cal_view_accounts(view, &account, 1U);
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	test_expect("menu-count-account", test_menu_count(view, ui, style, 378) == 11U);
	(void)test_menu_open(view, ui, style, 378);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	calendars = cal_picture_calendars(cal_model_take(), &count);
	test_expect("menu-account-mute", count > CAL_LOCAL_MAX && calendars[CAL_LOCAL_MAX].quiet &&
		    test_menu_choice(view, CAL_CHOICE_QUIET, "A1/c0", 1, 0));
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	(void)test_save(view, style->canvas, prefix, "menu-account-muted", 0);
	(void)cal_view_accounts(view, NULL, 0U);
	cal_model_join(NULL);
	ce_ics_free(ics);
	test_menu_clear(view);
}

/* The "…", presses outside, a long press, a menu at the window's bottom and a scroll. */
static void
test_menu_presses(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const char *prefix)
{
	struct kl_event event;
	struct kl_rect row;
	struct cal_date selected;
	int tabs;
	int x;
	int y;

	/* The keys alone: Tab to a row's "…", Enter opens, arrows move and Enter does it. */
	for (tabs = 0; tabs < 40; tabs++) {
		test_menu_key(view, ui, style, KL_KEY_TAB, 0U);
		if (kl_ui_has_focus(ui, CAL_ID_ROW_MORE + CAL_WORK, 0U))
			break;
	}
	test_expect("menu-tab", tabs < 40);
	(void)test_save(view, style->canvas, prefix, "menu-tab", 0);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("menu-keyboard", view->side.menu && strcmp(view->side.menu_key, "local/Work") == 0);
	test_menu_key(view, ui, style, KL_KEY_DOWN, 0U);
	test_menu_key(view, ui, style, KL_KEY_DOWN, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("menu-keyboard-color", view->side.menu == 0 && test_menu_choice(view, CAL_CHOICE_COLOR, "local/Work", 0, 0xef4444));

	/* A right click opens a row's menu; a press on the month closes it and chooses no day. */
	row = test_menu_open(view, ui, style, 144);
	selected = view->selected;
	test_sidebar_click(view, ui, style, TEST_BLANK_X, TEST_BLANK_Y);
	test_expect("menu-outside", view->side.menu == 0 && cal_same_day(&selected, &view->selected) && !view->editing);

	/* The "…" under the pointer opens it; another row's right click moves it there. */
	x = row.x + row.width - 14;
	y = row.y + row.height / 2;
	(void)kl_ui_pointer_motion(ui, (double)x, (double)y);
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	(void)test_save(view, style->canvas, prefix, "menu-hover", 0);
	test_sidebar_click(view, ui, style, x, y);
	test_expect("menu-more", view->side.menu && strcmp(view->side.menu_key, "local/Work") == 0 && view->choice_count == 0U);
	(void)test_menu_open(view, ui, style, 178);
	test_expect("menu-moved", view->side.menu && strcmp(view->side.menu_key, "local/Personal") == 0);
	test_menu_key(view, ui, style, KL_KEY_ESC, 0U);

	/* A dot pressed by the pointer colors the calendar. */
	row = test_menu_open(view, ui, style, 144);
	test_sidebar_click(view, ui, style, row.x + 6 + 52 + 26, row.y + 34 + 6 + 32 + 16);
	test_expect("menu-dot", view->side.menu == 0 && test_menu_choice(view, CAL_CHOICE_COLOR, "local/Work", 0, 0x14b8a6));

	/* A finger held on a row opens its menu. */
	test_now += 1000000U;
	(void)kl_ui_touch_down(ui, 1, (uint32_t)(test_now / 1000U), test_now, 60.0, 144.0);
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	test_now += 600000U;
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	while (kl_ui_take(ui, &event)) {
		if (event.kind == KL_EVENT_LONG_PRESS)
			cal_view_context(view, event.x, event.y);
	}
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	(void)kl_ui_touch_up(ui, 1, (uint32_t)(test_now / 1000U), test_now);
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	test_expect("menu-long-press", view->side.menu && strcmp(view->side.menu_key, "local/Work") == 0 && view->choice_count == 0U);
	test_menu_key(view, ui, style, KL_KEY_ESC, 0U);

	/* In a short window the menu of a row low in the sidebar opens over it, inside the window: its alerts' item is there. */
	test_menu_frame(view, ui, style, TEST_SHORT_MENU);
	row = test_menu_open(view, ui, style, 314);
	test_menu_frame(view, ui, style, TEST_SHORT_MENU);
	(void)test_save(view, style->canvas, prefix, "menu-bottom", 0);
	test_now += 1000000U;
	(void)kl_ui_pointer_motion(ui, (double)(row.x + 40), (double)(row.y - 204 - 2 + 150));
	(void)kl_ui_pointer_button(ui, 1, test_now);
	(void)kl_ui_pointer_button(ui, 0, test_now + 50000U);
	test_menu_frame(view, ui, style, TEST_SHORT_MENU);
	test_expect("menu-bottom-inside", view->side.menu == 0 && test_menu_choice(view, CAL_CHOICE_QUIET, "local/Run", 0, 0));

	/* A scrolled sidebar closes the menu. */
	test_menu_frame(view, ui, style, TEST_SCROLL_MENU);
	(void)test_menu_open(view, ui, style, 144);
	view->side_scroll.y = 20.0;
	test_menu_frame(view, ui, style, TEST_SCROLL_MENU);
	test_menu_frame(view, ui, style, TEST_SCROLL_MENU);
	test_expect("menu-scroll", view->side_scroll.y > 0.0 && view->side.menu == 0);
	view->side_scroll.y = 0.0;
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	test_menu_clear(view);
}

/* Deleting asks first; other files keep the folder; a folder of events alone goes. */
static void
test_menu_delete(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const char *prefix,
	const char *root)
{
	struct cal_data *data;
	char path[1100];
	FILE *file;
	unsigned run;

	/* An event and a file of the user's in Run. */
	(void)snprintf(path, sizeof(path), "%s/Run/e1.ics", root);
	file = fopen(path, "w");
	test_expect("menu-event", file != NULL);
	if (file == NULL)
		return;
	fprintf(file, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//EN\r\nBEGIN:VEVENT\r\nUID:e1\r\nDTSTAMP:20260101T000000Z\r\nSUMMARY:Lap\r\nDTSTART:20261007T090000\r\nDTEND:20261007T100000\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
	fclose(file);
	(void)snprintf(path, sizeof(path), "%s/Run/note.txt", root);
	file = fopen(path, "w");
	if (file != NULL)
		fclose(file);
	data = cal_store_read(root);
	test_expect("menu-read", data != NULL && cal_store_adopt(data) == 0);
	(void)cal_model_changed();
	test_menu_frame(view, ui, style, TEST_HEIGHT);

	/* "Delete..." asks; Esc keeps. */
	run = test_menu_list("Run");
	(void)test_menu_open(view, ui, style, 314);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	test_expect("menu-ask", view->side.asking && view->side.asking_list == run && cal_view_popup(view));
	(void)test_save(view, style->canvas, prefix, "menu-delete", 0);
	test_menu_key(view, ui, style, KL_KEY_ESC, 0U);
	test_expect("menu-ask-esc", view->side.asking == 0 && test_menu_there(root, "Run/e1.ics"));

	/* Enter deletes the event; the other file keeps the folder, and that is told. */
	(void)test_menu_open(view, ui, style, 314);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("menu-deleted", !test_menu_there(root, "Run/e1.ics") && test_menu_there(root, "Run/note.txt"));
	test_expect("menu-kept", strcmp(view->notice, "Other files are in it, so the folder was kept.") == 0);
	(void)test_save(view, style->canvas, prefix, "menu-kept", 0);

	/* A folder of nothing else goes whole. */
	view->notice[0] = '\0';
	(void)test_menu_open(view, ui, style, 280);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_menu_frame(view, ui, style, TEST_HEIGHT);
	test_menu_key(view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("menu-gone", !test_menu_there(root, "New Calendar") && view->notice[0] == '\0' && !view->side.asking);
	test_menu_clear(view);
}

/* The menu of a folder, the name taken and the question, in a language. */
static void
test_menu_language(
	const struct kl_style *style,
	const struct cal_date *today,
	const char *prefix,
	const char *language,
	const char *root)
{
	struct cal_view view;
	struct kl_ui *ui;
	char name[64];
	int error;

	(void)root;
	ui = kl_ui_create();
	error = kl_tr_open_directory("userland/desktop/locale", "calendar", language);
	if (error == 0)
		error = cal_view_init(&view, today, test_now);
	if (ui == NULL || error != 0) {
		test_expect("menu-language", 0);
		return;
	}
	test_cuts = 0;
	test_watch_cuts = 1;
	test_now += 1000000U;
	test_menu_frame(&view, ui, style, TEST_HEIGHT);
	(void)test_menu_open(&view, ui, style, 280);
	test_menu_frame(&view, ui, style, TEST_HEIGHT);
	(void)snprintf(name, sizeof(name), "menu-%s", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);
	test_expect(name, test_cuts == 0 && view.side.menu);

	/* The name taken, under the field. */
	test_menu_key(&view, ui, style, KL_KEY_ESC, 0U);
	test_menu_plus(&view, ui, style);
	test_menu_key(&view, ui, style, 19U, KL_MOD_SHIFT);
	test_menu_key(&view, ui, style, 22U, 0U);
	test_menu_key(&view, ui, style, 49U, 0U);
	test_menu_key(&view, ui, style, KL_KEY_ENTER, 0U);
	(void)snprintf(name, sizeof(name), "menu-taken-%s", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);
	test_expect(name, view.side.name_taken);
	test_menu_key(&view, ui, style, KL_KEY_ESC, 0U);

	/* The question. */
	(void)test_menu_open(&view, ui, style, 280);
	test_menu_key(&view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(&view, ui, style, KL_KEY_ENTER, 0U);
	test_menu_frame(&view, ui, style, TEST_HEIGHT);
	(void)snprintf(name, sizeof(name), "menu-delete-%s", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);
	test_expect(name, view.side.asking);
	test_menu_key(&view, ui, style, KL_KEY_ESC, 0U);
	test_watch_cuts = 0;
	cal_view_release(&view);
	kl_ui_destroy(ui);
	kl_tr_close();
}

/* A frame of the whole view at a height, and the one it asks for after. */
static void
test_menu_frame(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int height)
{
	test_menu_height = height;
	test_sidebar_frame(view, ui, style, TEST_WIDTH, height);
	test_sidebar_frame(view, ui, style, TEST_WIDTH, height);
}

/* A key pressed: a widget's, else the view's, as the window does. */
static void
test_menu_key(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t key,
	unsigned modifiers)
{
	struct kl_event event;

	test_now += 100000U;
	(void)kl_ui_key(ui, key, 1, modifiers);
	(void)kl_ui_key(ui, key, 0, modifiers);
	test_menu_frame(view, ui, style, test_menu_height);
	while (kl_ui_take(ui, &event)) {
		if (event.kind == KL_EVENT_KEY)
			cal_view_key(view, event.code, event.modifiers, test_now);
	}
	test_menu_frame(view, ui, style, test_menu_height);
}

/* Opens the menu of the row at a height by a right click; returns its row. */
static struct kl_rect
test_menu_open(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int y)
{
	test_now += 1000000U;
	cal_view_context(view, 60.0, (double)y);
	test_menu_frame(view, ui, style, test_menu_height);
	test_expect("menu-open", view->side.menu);
	return view->side.menu_row;
}

/* Presses the "+" of this computer's heading, at the right of Work's row a heading up. */
static void
test_menu_plus(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style)
{
	struct kl_rect row;

	row = test_menu_open(view, ui, style, 144);
	test_menu_key(view, ui, style, KL_KEY_ESC, 0U);
	test_sidebar_click(view, ui, style, row.x + row.width - 22, row.y - 15);
	test_menu_frame(view, ui, style, test_menu_height);
}

/* Takes the view's first choice of a kind for a calendar, and reports whether it says what was wanted. */
static int
test_menu_choice(
	struct cal_view *view,
	unsigned kind,
	const char *key,
	int shown,
	long value)
{
	size_t at;

	for (at = 0; at < view->choice_count; at++) {
		if (view->choices[at].kind != kind || strcmp(view->choices[at].key, key) != 0)
			continue;
		if (view->choices[at].shown != shown || view->choices[at].value != value)
			return 0;
		view->choice_count--;
		memmove(&view->choices[at], &view->choices[at + 1U], (view->choice_count - at) * sizeof(view->choices[0]));
		return 1;
	}

	return 0;
}

/* The number of items of the menu of the row at a height: Up from none is the last one. */
static unsigned
test_menu_count(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int y)
{
	unsigned count;

	(void)test_menu_open(view, ui, style, y);
	test_menu_key(view, ui, style, KL_KEY_UP, 0U);
	count = (unsigned)(view->side.menu_at + 1);
	test_menu_key(view, ui, style, KL_KEY_ESC, 0U);
	return count;
}

/* The number of the folder of a name, CAL_LOCAL_MAX when none. */
static unsigned
test_menu_list(
	const char *name)
{
	unsigned lists[CAL_LOCAL_MAX];
	size_t count;
	size_t at;

	count = cal_lists_sorted(lists);
	for (at = 0; at < count; at++) {
		if (strcmp(cal_list_name(lists[at]), name) == 0)
			return lists[at];
	}

	return CAL_LOCAL_MAX;
}

/* Whether a path under the root is there. */
static int
test_menu_there(
	const char *root,
	const char *path)
{
	struct stat found;
	char whole[1100];

	(void)snprintf(whole, sizeof(whole), "%s/%s", root, path);
	return stat(whole, &found) == 0;
}

/* Forgets the choices the view asked to keep. */
static void
test_menu_clear(
	struct cal_view *view)
{
	view->choice_count = 0U;
}

/* Passes or fails a check by name. */
static void
test_expect(
	const char *name,
	int good)
{
	if (good) {
		printf("PASS %s\n", name);
		return;
	}
	printf("FAIL %s\n", name);
	test_failures++;
}

/* Clicks at a point and types the digit 1 there. */
static void
test_type(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int x,
	int y)
{
	test_click(view, ui, style, x, y);
	test_frame(view, ui, style);
	(void)kl_ui_key(ui, 2U, 1, 0U);
	(void)kl_ui_key(ui, 2U, 0, 0U);
	test_frame(view, ui, style);
}

/*
 * A weekly event on Thursdays from the 8th and a three day event from the
 * 12th: the month's picture; the second turn opened by a double click, its
 * title and start saved on every turn (the end follows the start); Delete
 * asks how far, Cancel keeps and All Events removes.
 */
static void
test_repeats(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const char *prefix,
	const char *folder)
{
	struct cal_date today;
	const struct cal_item *items;
	char root[1024];
	char filled[512];
	size_t count;
	size_t series;
	int date_y;
	int cell_x;
	int cell_y;
	int y;

	(void)snprintf(root, sizeof(root), "%s-repeats", folder);
	test_expect("repeats-store", cal_store_open(root) == 0);
	test_put(root, "weekly", "SUMMARY:Sync\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\n");
	test_put(root, "camp", "SUMMARY:Camp\r\nDTSTART;VALUE=DATE:20261012\r\nDTEND;VALUE=DATE:20261015\r\n");
	test_expect("repeats-reopen", cal_store_open(root) == 0);
	today.year = 2026;
	today.month = 10;
	today.day = 5;
	test_expect("repeats-view", cal_view_init(view, &today, test_now) == 0);
	view->reduce_motion = 1;
	test_frame(view, ui, style);
	test_frame(view, ui, style);
	(void)test_save(view, style->canvas, prefix, "repeats-month", 0);

	/* Where the date field of the editor is, found on a new event's, which takes typing. */
	test_click(view, ui, style, TEST_GRID_X + 2 * TEST_COLUMN + 49, TEST_GRID_Y + 52 + 3 * TEST_ROW + 52);
	test_frame(view, ui, style);
	date_y = 0;
	for (y = 110; y < 220 && date_y == 0; y += 8) {
		(void)snprintf(filled, sizeof(filled), "%s", view->edit_date.text);
		test_type(view, ui, style, 1100, y);
		if (strcmp(filled, view->edit_date.text) != 0)
			date_y = y;
	}
	test_expect("date-field-found", date_y != 0);
	test_click(view, ui, style, TEST_CANCEL_X, TEST_SAVE_Y);
	test_frame(view, ui, style);

	/* The second turn, Thursday the 15th, opened by a double click on its pill. */
	cell_x = TEST_GRID_X + 4 * TEST_COLUMN + 49;
	cell_y = TEST_GRID_Y + 52 + 2 * TEST_ROW + 39;
	test_log_length = 0;
	test_log[0] = '\0';
	test_double(view, ui, style, cell_x, cell_y, 0);
	test_check("turn-open", "EDIT open index=");
	test_expect("turn-editable", view->editing && view->edit_repeats && !view->edit_fixed);
	test_expect("turn-date", strcmp(view->edit_date.text, "2026-10-15") == 0);
	(void)test_save(view, style->canvas, prefix, "repeats-editor", 0);
	/* A new title and start saved: every turn takes them, the end following. */
	kl_field_set(&view->edit_title, "Standup");
	kl_field_set(&view->edit_start, "11:00");
	test_log_length = 0;
	test_log[0] = '\0';
	test_click(view, ui, style, TEST_SAVE_X, TEST_SAVE_Y);
	test_expect("turn-asks", view->editing && view->edit_confirm == CAL_ASK_SAVE);
	test_click(view, ui, style, TEST_ASK_X, TEST_ASK_ALL_Y);
	test_check("turn-save", "list=Work date=2026-10-15 all_day=0 start=660 end=720 error=0");
	items = cal_items(&count);
	series = count == 2 && strcmp(items[0].title, "Standup") == 0 ? 0 : 1;
	test_expect("turn-saved-series", count == 2 && strcmp(items[series].title, "Standup") == 0 && items[series].date.day == 8 && items[series].start == 660 && items[series].end == 720);

	/* Delete asks first; Cancel keeps everything. */
	test_frame(view, ui, style);
	test_double(view, ui, style, cell_x, cell_y, 0);
	test_log_length = 0;
	test_log[0] = '\0';
	test_click(view, ui, style, TEST_SAVE_X - 192, TEST_SAVE_Y);
	test_frame(view, ui, style);
	test_expect("delete-asks", view->editing && view->edit_confirm);
	test_absent("delete-not-yet", "EVENT deleted");
	(void)test_save(view, style->canvas, prefix, "repeats-confirm", 0);
	test_click(view, ui, style, TEST_ASK_X, TEST_ASK_CANCEL_Y);
	test_frame(view, ui, style);
	(void)cal_items(&count);
	test_expect("delete-cancel", view->editing && !view->edit_confirm && count == 2);

	/* Delete All removes the series. */
	test_click(view, ui, style, TEST_SAVE_X - 192, TEST_SAVE_Y);
	test_frame(view, ui, style);
	test_log_length = 0;
	test_log[0] = '\0';
	test_click(view, ui, style, TEST_ASK_X, TEST_ASK_ALL_Y);
	test_check("delete-all", "EVENT deleted index=");
	(void)cal_items(&count);
	test_expect("delete-all-gone", !view->editing && count == 1);
}

/*
 * Keeps a log line of the view for the checks.
 */
void
cal_log(
	const char *format,
	...)
{
	va_list arguments;
	int length;

	/* The line, after the others. */
	va_start(arguments, format);
	length = vsnprintf(test_log + test_log_length, sizeof(test_log) - test_log_length - 1U, format, arguments);
	va_end(arguments);
	if (length < 0 || (size_t)length >= sizeof(test_log) - test_log_length - 1U)
		return;

	/* The line's end. */
	test_log_length += (size_t)length;
	test_log[test_log_length] = '\n';
	test_log_length++;
	test_log[test_log_length] = '\0';
}

/*
 * Draws one frame of the view as the window does, and gives the keys no
 * widget took to the view.
 */
static void
test_frame(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style)
{
	struct kl_event event;
	int taken;

	/* The frame. */
	view->again = 0;
	kl_ui_begin(ui, test_now);
	cal_view_draw(view, ui, style, test_width, TEST_HEIGHT, test_now);
	(void)kl_ui_end(ui, test_now);

	/* Once more when the view asks, as the window draws it. */
	if (view->again) {
		view->again = 0;
		kl_ui_begin(ui, test_now);
		cal_view_draw(view, ui, style, test_width, TEST_HEIGHT, test_now);
		(void)kl_ui_end(ui, test_now);
	}

	/* The keys no widget took. */
	for (;;) {
		taken = kl_ui_take(ui, &event);
		if (!taken)
			break;

		/* A key is the view's. */
		if (event.kind == KL_EVENT_KEY)
			cal_view_key(view, event.code, event.modifiers, test_now);
	}
}

/*
 * Clicks at a point: the pointer goes there, presses and releases, and a
 * frame takes the click.
 */
static void
test_click(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int x,
	int y)
{
	/* A second after the last, so that it is a single click. */
	test_now += 1000000U;
	(void)kl_ui_pointer_motion(ui, (double)x, (double)y);
	(void)kl_ui_pointer_button(ui, 1, test_now);
	(void)kl_ui_pointer_button(ui, 0, test_now + 50000U);
	test_frame(view, ui, style);
}

/*
 * Clicks twice at a point within a double click's time (with a finger:
 * taps twice), a frame after each, and the frames a tap waits for.
 */
static void
test_double(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int x,
	int y,
	int finger)
{
	int i;

	/* Two presses and releases 150 ms apart. */
	test_now += 1000000U;
	for (i = 0; i < 2; i++) {
		if (finger) {
			(void)kl_ui_touch_down(ui, 7, test_now, test_now, (double)x, (double)y);
			(void)kl_ui_touch_up(ui, 7, test_now + 50000U, test_now + 50000U);
		} else {
			(void)kl_ui_pointer_motion(ui, (double)x, (double)y);
			(void)kl_ui_pointer_button(ui, 1, test_now);
			(void)kl_ui_pointer_button(ui, 0, test_now + 50000U);
		}

		/* The frame after it. */
		test_now += 150000U;
		test_frame(view, ui, style);
	}

	/* The frames after, as the window would draw while a tap is pending. */
	for (i = 0; i < 3; i++) {
		test_now += 200000U;
		test_frame(view, ui, style);
	}
}

/*
 * Checks that the view logged a line, and empties the log.
 */
static void
test_check(
	const char *name,
	const char *expected)
{
	const char *found;

	/* The line among those logged. */
	found = strstr(test_log, expected);
	if (found == NULL) {
		printf("FAIL %s expected \"%s\" in:\n%s", name, expected, test_log);
		test_failures++;
	} else {
		printf("PASS %s\n", name);
	}

	/* The next check reads only what comes after. */
	test_log_length = 0;
	test_log[0] = '\0';
}

/*
 * Checks that the view logged a line, and keeps the log for the next check.
 */
static void
test_has(
	const char *name,
	const char *expected)
{
	const char *found;

	/* The line among those logged. */
	found = strstr(test_log, expected);
	if (found == NULL) {
		printf("FAIL %s expected \"%s\" in:\n%s", name, expected, test_log);
		test_failures++;
	} else {
		printf("PASS %s\n", name);
	}
}

/*
 * Checks that the view logged no line with some words, and empties the log.
 */
static void
test_absent(
	const char *name,
	const char *unexpected)
{
	const char *found;

	/* No such line among those logged. */
	found = strstr(test_log, unexpected);
	if (found != NULL) {
		printf("FAIL %s unexpected \"%s\" in:\n%s", name, unexpected, test_log);
		test_failures++;
	} else {
		printf("PASS %s\n", name);
	}

	/* The next check reads only what comes after. */
	test_log_length = 0;
	test_log[0] = '\0';
}

/*
 * In a window too narrow for the panel, clicks where a day has
 * no item: the editor opens over the months, the months under it take no
 * click, and its Save keeps the new event (on the 27th, from 9 to 10); the
 * window is wide again after.
 */
static void
test_narrow(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const char *prefix)
{
	struct kl_canvas narrow;
	struct kl_style narrow_style;
	const char *found;
	int error;
	int x;
	int y;
	int width;
	int height;
	int scanned;

	/* The narrower canvas on the same pixels, and its style. */
	error = kl_canvas_init(&narrow, style->canvas->pixels, TEST_WIDTH, TEST_NARROW_WIDTH, TEST_HEIGHT);
	if (error != 0) {
		printf("FAIL narrow canvas error=%d\n", error);
		test_failures++;
		return;
	}

	/* Its first frame: today's cell (Monday the 5th) says where it went. */
	narrow_style = *style;
	narrow_style.canvas = &narrow;
	test_width = TEST_NARROW_WIDTH;
	test_now += 1000000U;
	test_frame(view, ui, &narrow_style);
	found = strstr(test_log, "CELL today ");
	scanned = 0;
	if (found != NULL)
		scanned = sscanf(found, "CELL today x=%d y=%d width=%d height=%d", &x, &y, &width, &height);
	if (scanned != 4) {
		printf("FAIL narrow-cell\n%s", test_log);
		test_failures++;
		test_width = TEST_WIDTH;
		kl_canvas_release(&narrow);
		return;
	}

	/* Tuesday the 27th, three weeks under the 5th, low in its cell where it has no item: the editor over the months. */
	test_log_length = 0;
	test_log[0] = '\0';
	test_click(view, ui, &narrow_style, x + width + width / 2, y + 3 * height + height - 12);
	test_has("narrow-blank", "BLANK date=2026-10-27 mode=Month");
	test_check("narrow-new", "EDIT new list=Work");
	(void)test_save(view, &narrow, prefix, "narrow-editor", 0);

	/* The 26th, left of the editor's card: the months under it take no click. */
	test_click(view, ui, &narrow_style, x + width / 2, y + 3 * height + height - 12);
	test_absent("narrow-veil", "BLANK");

	/* Save over the months keeps the new event of the 27th. */
	test_click(view, ui, &narrow_style, TEST_NARROW_SAVE_X, TEST_NARROW_SAVE_Y);
	test_check("narrow-save", "list=Work date=2026-10-27 all_day=0 start=540 end=600 error=0");

	/* The window wide again. */
	test_width = TEST_WIDTH;
	test_frame(view, ui, style);
	kl_canvas_release(&narrow);
	test_log_length = 0;
	test_log[0] = '\0';
}

/*
 * Writes a canvas as PREFIX-NAME.ppm, or on glass as PREFIX-NAME.pam with
 * its alpha and PREFIX-NAME.panels; nonzero when it cannot.
 */
static int
test_save(
	struct cal_view *view,
	const struct kl_canvas *canvas,
	const char *prefix,
	const char *name,
	int glass)
{
	struct kl_glass_panel panels[4];
	const char *extension;
	char path[512];
	FILE *file;
	uint32_t pixel;
	size_t count;
	size_t i;
	int x;
	int y;

	/* The picture's file: PAM with its alpha on glass, else PPM. */
	extension = "ppm";
	if (glass)
		extension = "pam";
	(void)snprintf(path, sizeof(path), "%s-%s.%s", prefix, name, extension);
	file = fopen(path, "wb");
	if (file == NULL)
		return -1;

	/* The header. */
	if (glass)
		fprintf(file, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", canvas->width, canvas->height);
	else
		fprintf(file, "P6\n%d %d\n255\n", canvas->width, canvas->height);

	/* Each pixel's red, green and blue, and on glass its alpha. */
	for (y = 0; y < canvas->height; y++) {
		for (x = 0; x < canvas->width; x++) {
			pixel = canvas->pixels[(size_t)y * canvas->stride + (size_t)x];
			fputc((int)((pixel >> 16) & 0xffU), file);
			fputc((int)((pixel >> 8) & 0xffU), file);
			fputc((int)(pixel & 0xffU), file);
			if (glass)
				fputc((int)((pixel >> 24) & 0xffU), file);
		}
	}

	/* The picture is written. */
	fclose(file);
	if (!glass)
		return 0;

	/* On glass, the panels' file. */
	(void)snprintf(path, sizeof(path), "%s-%s.panels", prefix, name);
	file = fopen(path, "w");
	if (file == NULL)
		return -1;

	/* A line each. */
	count = cal_view_panels(view, canvas->width, canvas->height, panels, 4U);
	for (i = 0; i < count; i++)
		fprintf(file, "%d %d %d %d %d\n", (int)panels[i].x, (int)panels[i].y, (int)panels[i].width, (int)panels[i].height, (int)panels[i].radius);

	/* Succeeded: both are written. */
	fclose(file);
	return 0;
}

/* The appearance libkeiland's theme asks for: the test's (the host test has no compositor to ask). */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	/* What the test set. */
	return test_appearance;
}

/*
 * The copy of a whole calendar of an account: the menu's item, the question,
 * how far it is with "Stop", and the end, in each language.
 */
static void
test_copy_card(
	const struct kl_style *style,
	const struct cal_date *today,
	const char *prefix,
	const char *folder)
{
	static const char *const languages[] = { "en", "ja", "de", "es", "fr", "zh" };
	struct cal_calendar calendars[3];
	struct cal_part *part;
	struct cal_days days;
	char root[1024];
	size_t at;

	/* A store of its own, and an account: a calendar held for some months, one empty. */
	(void)snprintf(root, sizeof(root), "%s-all", folder);
	test_expect("all-store", cal_store_open(root) == 0);
	(void)cal_model_changed();
	memset(calendars, 0, sizeof(calendars));
	for (at = 0; at < 3U; at++) {
		(void)snprintf(calendars[at].key, sizeof(calendars[at].key), "A1/c%zu", at);
		(void)snprintf(calendars[at].name, sizeof(calendars[at].name), "%s", at == 0U ? "Office" : at == 1U ? "Empty" : "Team");
		(void)snprintf(calendars[at].heading, sizeof(calendars[at].heading), "aki@example.com");
		calendars[at].color = KL_RGB(0x0f766eU);
		calendars[at].shown = 1;
		calendars[at].events = at == 1U ? 0U : 3U;
	}
	(void)snprintf(calendars[0].from, sizeof(calendars[0].from), "20250101");
	(void)snprintf(calendars[0].to, sizeof(calendars[0].to), "20271231");
	cal_model_days(&days);
	part = cal_part_make(&days, calendars, 3U, NULL, 0U);
	test_expect("all-part", part != NULL);
	cal_model_join(part);

	for (at = 0; at < sizeof(languages) / sizeof(languages[0]); at++)
		test_copy_language(style, today, prefix, languages[at]);
	cal_model_join(NULL);
}

/* The card's states in one language, nothing of the program's cut. */
static void
test_copy_language(
	const struct kl_style *style,
	const struct cal_date *today,
	const char *prefix,
	const char *language)
{
	struct ca_all_state state;
	struct cal_account accounts[2];
	struct cal_view view;
	struct kl_ui *ui;
	char key[CAL_KEY_ROOM];
	char name[64];
	int translated;
	int error;
	int found;

	ui = kl_ui_create();
	error = 0;
	translated = strcmp(language, "en") != 0;
	if (translated)
		error = kl_tr_open_directory("userland/desktop/locale", "calendar", language);
	if (error == 0)
		error = cal_view_init(&view, today, test_now);
	if (ui == NULL || error != 0) {
		test_expect("all-view", 0);
		return;
	}
	memset(accounts, 0, sizeof(accounts));
	(void)snprintf(accounts[0].id, sizeof(accounts[0].id), "A1");
	(void)snprintf(accounts[0].address, sizeof(accounts[0].address), "aki@example.com");
	accounts[0].first = CAL_LOCAL_MAX;
	accounts[0].count = 3U;
	accounts[1] = accounts[0];
	(void)snprintf(accounts[1].id, sizeof(accounts[1].id), "B1");
	accounts[1].first = CAL_LOCAL_MAX + 3U;
	accounts[1].count = 0U;
	test_sidebar_accounts(&view, accounts, CAL_ACCOUNT_CALM);
	test_cuts = 0;
	test_watch_cuts = translated;
	test_now += 1000000U;
	test_menu_frame(&view, ui, style, TEST_HEIGHT);

	/* A calendar without events: the item cannot be pressed. */
	found = test_copy_menu(&view, ui, style, "A1/c1");
	test_expect("all-empty-menu", found);
	test_menu_key(&view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(&view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("all-empty", view.all.state == CAL_ALL_NONE);
	test_menu_key(&view, ui, style, KL_KEY_ESC, 0U);

	/* The item, then the question. */
	found = test_copy_menu(&view, ui, style, "A1/c0");
	test_expect("all-menu", found);
	(void)snprintf(name, sizeof(name), "all-menu-%s", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);
	test_menu_key(&view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(&view, ui, style, KL_KEY_ENTER, 0U);
	test_menu_frame(&view, ui, style, TEST_HEIGHT);
	(void)snprintf(name, sizeof(name), "all-ask-%s", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);
	test_expect(name, view.all.state == CAL_ALL_ASK && cal_view_popup(&view) && cal_view_take_all(&view, key, sizeof(key)) == 0);

	/* "Copy": the window is asked to start, and the card shows how far. */
	test_menu_key(&view, ui, style, KL_KEY_ENTER, 0U);
	error = cal_view_take_all(&view, key, sizeof(key));
	test_expect("all-start", error == CAL_ALL_START && strcmp(key, "A1/c0") == 0 && view.all.state == CAL_ALL_RUNNING && !cal_view_popup(&view));
	memset(&state, 0, sizeof(state));
	state.done = 1U;
	state.count = 3U;
	cal_view_all(&view, &state);
	test_menu_frame(&view, ui, style, TEST_HEIGHT);
	(void)snprintf(name, sizeof(name), "all-running-%s", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);
	test_expect(name, view.all.card.width > 0);

	/* While it runs, the item cannot be pressed. */
	found = test_copy_menu(&view, ui, style, "A1/c2");
	test_menu_key(&view, ui, style, KL_KEY_UP, 0U);
	test_menu_key(&view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("all-one-at-a-time", found && view.all.state == CAL_ALL_RUNNING);
	test_menu_key(&view, ui, style, KL_KEY_ESC, 0U);

	/* "Stop" asks the window; a copy stopped shows nothing more. */
	test_sidebar_click(&view, ui, style, view.all.card.x + view.all.card.width - 30, view.all.card.y + view.all.card.height - 28);
	error = cal_view_take_all(&view, key, sizeof(key));
	test_expect("all-stop", error == CAL_ALL_STOP);
	state.finished = 1;
	state.error = ECANCELED;
	cal_view_all(&view, &state);
	test_expect("all-stopped", view.all.state == CAL_ALL_NONE);

	/* The end: what was copied and what was not. */
	view.all.state = CAL_ALL_RUNNING;
	state.done = 3U;
	state.left_out = 1U;
	state.lacking = 2U;
	state.error = 0;
	(void)snprintf(state.name, sizeof(state.name), "Office 2");
	cal_view_all(&view, &state);
	test_menu_frame(&view, ui, style, TEST_HEIGHT);
	(void)snprintf(name, sizeof(name), "all-end-%s", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);
	test_expect(name, view.all.state == CAL_ALL_END);
	test_menu_key(&view, ui, style, KL_KEY_ENTER, 0U);
	test_expect("all-end-ok", view.all.state == CAL_ALL_NONE);

	/* The end of a copy that had no room. */
	view.all.state = CAL_ALL_RUNNING;
	state.error = ENOSPC;
	cal_view_all(&view, &state);
	test_menu_frame(&view, ui, style, TEST_HEIGHT);
	(void)snprintf(name, sizeof(name), "all-no-room-%s", language);
	(void)test_save(&view, style->canvas, prefix, name, 0);
	test_expect(name, view.all.state == CAL_ALL_END);
	test_menu_key(&view, ui, style, KL_KEY_ESC, 0U);
	test_expect("all-no-room-ok", view.all.state == CAL_ALL_NONE);
	(void)snprintf(name, sizeof(name), "all-%s-cut", language);
	test_expect(name, test_cuts == 0);

	test_watch_cuts = 0;
	cal_view_release(&view);
	kl_ui_destroy(ui);
	if (translated)
		kl_tr_close();
}

/* Opens the menu of the row of a calendar by right clicks down the sidebar; 1 when it opened. */
static int
test_copy_menu(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const char *key)
{
	int y;

	for (y = 98; y < TEST_HEIGHT; y += 12) {
		test_now += 1000000U;
		cal_view_context(view, 60.0, (double)y);
		test_menu_frame(view, ui, style, TEST_HEIGHT);
		if (view->side.menu && strcmp(view->side.menu_key, key) == 0)
			return 1;
		if (view->side.menu)
			test_menu_key(view, ui, style, KL_KEY_ESC, 0U);
	}

	return 0;
}
