/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drives Calendar's view (userland/desktop/calendar/view.c) on the host as
 * its window would and checks what a kind of event dropped on a day does:
 * an event of the whole day is kept at once, in the store and in its file,
 * and opened in the editor.  The drop is made with the mouse and with a
 * finger, on the months, a week, a day and the grey days of the months
 * before and after, with a hidden calendar, and with a folder that cannot
 * be written.
 *
 *     calendar-icon-drop-host-test FONT FALLBACK FOLDER
 *
 * Today is fixed at 2026-12-29.  Prints a line for each check that fails;
 * the last line is "calendar-icon-drop-host-test: PASS" or "... FAIL (n)".
 */

#include "userland/desktop/calendar/calendar.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The window's size. */
#define TEST_WIDTH		1280
#define TEST_HEIGHT		800

/* The editor's buttons in the panel, and its "All day" switch. */
#define TEST_SAVE_X		1226
#define TEST_CANCEL_X		(TEST_SAVE_X - 78)
#define TEST_DELETE_X		(TEST_SAVE_X - 192)
#define TEST_BUTTON_Y		770
#define TEST_SWITCH_X		1230
#define TEST_SWITCH_Y		126

/* The title field's widget id (CAL_ID_EDIT_TITLE of view.c). */
#define TEST_ID_TITLE		17U

/* The key of the letter A. */
#define TEST_KEY_A		30U

/* The log the view wrote, for the checks. */
static char test_log[65536];
static size_t test_log_length;

/* The checks that failed. */
static unsigned test_failures;

/* The frame's time. */
static uint64_t test_now = 1000000000U;

/* What the view draws into. */
static struct kl_canvas test_canvas;
static struct kl_style test_style;
static struct kl_text test_text;
static struct kl_ui *test_ui;
static struct cal_view test_view;
static uint32_t *test_pixels;
static const char *test_folder;

int main(int argc, char **argv);
static void test_frame(void);
static void test_settle(void);
static void test_click(int x, int y);
static void test_expect(const char *name, int ok);
static void test_log_clear(void);
static int test_log_has(const char *words);
static const struct cal_cell *test_cell(int year, int month, int day, int inside);
static const struct cal_drag_source *test_source(int kind);
static void test_drag_mouse(int kind, double x, double y);
static void test_drag_touch(int kind, double x, double y, int cancel);
static void test_drop_on(int kind, const struct cal_cell *cell);
static void test_editor_cancel(void);
static size_t test_count(void);
static const struct cal_item *test_item(size_t index);
static int test_event_on(long index, enum cal_list list, int year, int month, int day);
static int test_file_has(const struct cal_item *item, const char *words);
static int test_file_exists(const struct cal_item *item);
static void test_item_path(const struct cal_item *item, char *path, size_t size);
static void test_mouse(void);
static void test_touch(void);
static void test_places(void);
static void test_hidden(void);
static void test_unwritable(void);
static void test_reopen(void);
static void test_today(void);

/*
 * Opens a fresh store and view, then runs each check.
 */
int
main(
	int argc,
	char **argv)
{
	struct cal_date today;
	int error;

	/* The fonts and the folder. */
	if (argc != 4) {
		fprintf(stderr, "usage: calendar-icon-drop-host-test FONT FALLBACK FOLDER\n");
		return 2;
	}
	test_folder = argv[3];

	/* The fonts. */
	kl_text_companions("userland/desktop/fonts/mahora/Mahora-Bold.ttf", "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	error = kl_text_open(&test_text, argv[1], argv[2]);
	if (error != 0)
		return 2;

	/* The canvas, the input and the style. */
	test_pixels = calloc((size_t)TEST_WIDTH * TEST_HEIGHT, sizeof(test_pixels[0]));
	if (test_pixels == NULL)
		return 2;
	error = kl_canvas_init(&test_canvas, test_pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0)
		return 2;
	test_ui = kl_ui_create();
	if (test_ui == NULL)
		return 2;
	test_style.canvas = &test_canvas;
	test_style.text = &test_text;
	test_style.theme = kl_theme_default();
	test_style.glass = 0;

	/* A fresh store and the view on Tuesday 29 December 2026. */
	error = cal_store_open(test_folder);
	if (error != 0)
		return 2;
	today.year = 2026;
	today.month = 12;
	today.day = 29;
	error = cal_view_init(&test_view, &today, test_now);
	if (error != 0)
		return 2;
	test_settle();

	/* The checks. */
	test_mouse();
	test_touch();
	test_places();
	test_hidden();
	test_unwritable();
	test_reopen();
	test_today();

	/* Everything goes. */
	cal_view_release(&test_view);
	cal_store_close();
	kl_ui_destroy(test_ui);
	kl_canvas_release(&test_canvas);
	free(test_pixels);
	kl_text_close(&test_text);

	/* The result. */
	if (test_failures != 0U) {
		printf("calendar-icon-drop-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded. */
	printf("calendar-icon-drop-host-test: PASS\n");
	return 0;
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

/* The light appearance: the host test has no compositor to ask. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	/* The light appearance. */
	return KL_APPEARANCE_LIGHT;
}

/* Draws one frame of the view as the window does. */
static void
test_frame(void)
{
	struct kl_event event;
	int taken;
	int turns;

	/* The frame, and one more when what was drawn is old. */
	for (turns = 0; turns < 3; turns++) {
		test_view.again = 0;
		kl_ui_begin(test_ui, test_now);
		cal_view_draw(&test_view, test_ui, &test_style, TEST_WIDTH, TEST_HEIGHT, test_now);
		(void)kl_ui_end(test_ui, test_now);
		if (!test_view.again)
			break;
	}

	/* The keys no widget took. */
	for (;;) {
		taken = kl_ui_take(test_ui, &event);
		if (!taken)
			break;
		if (event.kind == KL_EVENT_KEY)
			cal_view_key(&test_view, event.code, event.modifiers, test_now);
	}
}

/* Draws frames until the months' glide, a page's turn and a cell's sink are over. */
static void
test_settle(void)
{
	int i;

	/* Forty frames of 16 ms and one a second later. */
	for (i = 0; i < 40; i++) {
		test_now += 16000U;
		test_frame();
	}
	test_now += 1000000U;
	test_frame();
}

/* A click at a point, a second after the last input. */
static void
test_click(
	int x,
	int y)
{
	test_now += 1000000U;
	(void)kl_ui_pointer_motion(test_ui, (double)x, (double)y);
	(void)kl_ui_pointer_button(test_ui, 1, test_now);
	(void)kl_ui_pointer_button(test_ui, 0, test_now + 50000U);
	test_frame();
}

/* Counts and names a check that does not hold. */
static void
test_expect(
	const char *name,
	int ok)
{
	if (ok)
		return;
	printf("FAIL %s\n%s", name, test_log);
	test_failures++;
}

/* Empties the log. */
static void
test_log_clear(void)
{
	test_log_length = 0;
	test_log[0] = '\0';
}

/* Whether the log holds some words. */
static int
test_log_has(
	const char *words)
{
	return strstr(test_log, words) != NULL;
}

/* The cell of the last frame of a day, of its month or grey (inside 0), NULL when none. */
static const struct cal_cell *
test_cell(
	int year,
	int month,
	int day,
	int inside)
{
	const struct cal_cell *cell;
	size_t i;

	for (i = 0; i < test_view.cell_count; i++) {
		cell = &test_view.cells[i];
		if (cell->date.year == year && cell->date.month == month && cell->date.day == day && cell->inside == inside)
			return cell;
	}
	return NULL;
}

/* The card of the last frame a kind is dragged by, NULL when none. */
static const struct cal_drag_source *
test_source(
	int kind)
{
	size_t i;

	for (i = 0; i < test_view.drag_source_count; i++) {
		if (test_view.drag_sources[i].kind == kind)
			return &test_view.drag_sources[i];
	}
	return NULL;
}

/* A card dragged by the mouse to a point and let go. */
static void
test_drag_mouse(
	int kind,
	double x,
	double y)
{
	const struct cal_drag_source *source;
	double from_x;
	double from_y;

	/* Its card, pressed. */
	source = test_source(kind);
	if (source == NULL) {
		test_expect("drag-source", 0);
		return;
	}
	from_x = (double)source->rect.x + (double)source->rect.width / 2.0;
	from_y = (double)source->rect.y + (double)source->rect.height / 2.0;
	test_now += 2000000U;
	(void)kl_ui_pointer_motion(test_ui, from_x, from_y);
	(void)kl_ui_pointer_button(test_ui, 1, test_now);
	test_frame();

	/* Moved over the point and let go. */
	(void)kl_ui_pointer_motion(test_ui, from_x - 40.0, from_y + 40.0);
	test_frame();
	(void)kl_ui_pointer_motion(test_ui, x, y);
	test_frame();
	(void)kl_ui_pointer_button(test_ui, 0, test_now + 20000U);
	test_frame();
	test_frame();
}

/* A card dragged by a finger to a point, then lifted or cancelled. */
static void
test_drag_touch(
	int kind,
	double x,
	double y,
	int cancel)
{
	const struct cal_drag_source *source;
	int begun;

	source = test_source(kind);
	if (source == NULL) {
		test_expect("touch-source", 0);
		return;
	}
	test_now += 2000000U;
	begun = cal_view_drag_begin(&test_view, (double)source->rect.x + 20.0, (double)source->rect.y + 20.0);
	test_expect("touch-begin", begun == 1);
	(void)cal_view_drag_move(&test_view, x, y);
	test_frame();
	(void)cal_view_drag_end(&test_view, x, y, test_now, cancel);
	test_frame();
	test_frame();
}

/* A card dragged by the mouse to the middle of a cell's seen part. */
static void
test_drop_on(
	int kind,
	const struct cal_cell *cell)
{
	struct kl_rect rect;

	if (cell == NULL) {
		test_expect("drop-cell", 0);
		return;
	}
	rect = cell->rect;
	test_drag_mouse(kind, (double)rect.x + (double)rect.width / 2.0, (double)rect.y + (double)rect.height / 2.0);
}

/* The editor closed by its Cancel. */
static void
test_editor_cancel(void)
{
	test_click(TEST_CANCEL_X, TEST_BUTTON_Y);
	test_expect("editor-cancel", !test_view.editing);
	test_settle();
}

/* The items in the store. */
static size_t
test_count(void)
{
	size_t count;

	(void)cal_items(&count);
	return count;
}

/* One item of the store. */
static const struct cal_item *
test_item(
	size_t index)
{
	const struct cal_item *items;
	size_t count;

	items = cal_items(&count);
	if (index >= count)
		return NULL;
	return &items[index];
}

/* Whether an item is an event of the whole day of a calendar on a day. */
static int
test_event_on(
	long index,
	enum cal_list list,
	int year,
	int month,
	int day)
{
	const struct cal_item *item;

	item = test_item((size_t)index);
	if (item == NULL || item->memo)
		return 0;
	if (item->list != list || !item->all_day)
		return 0;
	return item->date.year == year && item->date.month == month && item->date.day == day;
}

/* Where an event's file is. */
static void
test_item_path(
	const struct cal_item *item,
	char *path,
	size_t size)
{
	(void)snprintf(path, size, "%s/%s/%s", test_folder, cal_list_name(item->list), item->file);
}

/* Whether an event's file holds some words. */
static int
test_file_has(
	const struct cal_item *item,
	const char *words)
{
	char path[1024];
	char text[8192];
	size_t length;
	FILE *file;

	if (item == NULL)
		return 0;
	test_item_path(item, path, sizeof(path));
	file = fopen(path, "rb");
	if (file == NULL)
		return 0;
	length = fread(text, 1U, sizeof(text) - 1U, file);
	fclose(file);
	text[length] = '\0';
	return strstr(text, words) != NULL;
}

/* Whether an event's file is there. */
static int
test_file_exists(
	const struct cal_item *item)
{
	char path[1024];
	struct stat found;

	test_item_path(item, path, sizeof(path));
	return stat(path, &found) == 0;
}

/*
 * A drag by the mouse onto a day of the month: one event more, of the whole
 * day, in its file, open in the editor with the title taking what is typed;
 * Cancel keeps it and Delete removes it.
 */
static void
test_mouse(void)
{
	const struct cal_cell *cell;
	struct cal_item kept;
	char path[1024];
	struct stat found;
	int status;
	int focused;

	/* Onto Wednesday the 30th. */
	test_log_clear();
	cell = test_cell(2026, 12, 30, 1);
	test_drop_on(0, cell);
	test_expect("mouse-count", test_count() == 1U);
	test_expect("mouse-event", test_event_on(0, CAL_WORK, 2026, 12, 30));
	test_expect("mouse-title", test_item(0) != NULL && strcmp(test_item(0)->title, "New Work Event") == 0);
	test_expect("mouse-log-drop", test_log_has("DROP list=Work date=2026-12-30\n"));
	test_expect("mouse-log-added", test_log_has("EVENT added index=0 list=Work date=2026-12-30 all_day=1 start=540 end=600 error=0\n"));
	test_expect("mouse-log-open", test_log_has("EDIT open index=0 memo=0\n"));
	test_expect("mouse-editor", test_view.editing && test_view.edit_index == 0);
	test_expect("mouse-notice", strcmp(test_view.notice, "Added to December 30.") == 0);
	test_expect("mouse-file-start", test_file_has(test_item(0), "DTSTART;VALUE=DATE:20261230\r\n"));
	test_expect("mouse-file-end", test_file_has(test_item(0), "DTEND;VALUE=DATE:20261231\r\n"));

	/* The title has the keyboard with all of it selected: a letter replaces it. */
	focused = kl_ui_has_focus(test_ui, TEST_ID_TITLE, 0U);
	test_expect("mouse-focus", focused);
	(void)kl_ui_key(test_ui, TEST_KEY_A, 1, 0U);
	test_frame();
	(void)kl_ui_key(test_ui, TEST_KEY_A, 0, 0U);
	test_frame();
	test_expect("mouse-typed", strcmp(test_view.edit_title.text, "a") == 0);

	/* Cancel keeps the event and its file. */
	test_editor_cancel();
	test_expect("cancel-count", test_count() == 1U);
	test_expect("cancel-title", test_item(0) != NULL && strcmp(test_item(0)->title, "New Work Event") == 0);
	test_expect("cancel-file", test_item(0) != NULL && test_file_exists(test_item(0)));

	/* Opened again from its pill and deleted: both go. */
	cell = test_cell(2026, 12, 30, 1);
	if (cell == NULL || test_item(0) == NULL) {
		test_expect("delete-cell", 0);
		return;
	}
	kept = *test_item(0);
	test_click(cell->rect.x + cell->rect.width / 2, cell->rect.y + 39);
	test_now += 150000U;
	(void)kl_ui_pointer_button(test_ui, 1, test_now);
	(void)kl_ui_pointer_button(test_ui, 0, test_now + 50000U);
	test_frame();
	test_settle();
	test_expect("delete-open", test_view.editing && test_view.edit_index == 0);
	test_click(TEST_DELETE_X, TEST_BUTTON_Y);
	test_expect("delete-count", test_count() == 0U);
	test_item_path(&kept, path, sizeof(path));
	status = stat(path, &found);
	test_expect("delete-file", status != 0);
	test_settle();
}

/*
 * The same with a finger, which leaves the keyboard alone; a cancelled drag
 * makes nothing.
 */
static void
test_touch(void)
{
	const struct cal_cell *cell;
	int focused;

	/* Cancelled over Monday the 28th: nothing. */
	test_log_clear();
	cell = test_cell(2026, 12, 28, 1);
	if (cell == NULL) {
		test_expect("touch-cell", 0);
		return;
	}
	kl_ui_clear_focus(test_ui);
	test_drag_touch(1, (double)cell->rect.x + 40.0, (double)cell->rect.y + 40.0, 1);
	test_expect("touch-cancel-count", test_count() == 0U);
	test_expect("touch-cancel-log", !test_log_has("DROP"));

	/* Lifted over it: an event of the whole day, no keyboard. */
	cell = test_cell(2026, 12, 28, 1);
	if (cell == NULL) {
		test_expect("touch-cell", 0);
		return;
	}
	test_drag_touch(1, (double)cell->rect.x + 40.0, (double)cell->rect.y + 40.0, 0);
	test_expect("touch-count", test_count() == 1U);
	test_expect("touch-event", test_event_on(0, CAL_PERSONAL, 2026, 12, 28));
	test_expect("touch-editor", test_view.editing && test_view.edit_index == 0);
	focused = kl_ui_has_focus(test_ui, TEST_ID_TITLE, 0U);
	test_expect("touch-no-focus", !focused);
	test_expect("touch-title", strcmp(test_view.edit_title.text, "New Personal Event") == 0);
	test_editor_cancel();
}

/*
 * The week and the day take a drop anywhere in a column; a grey day of the
 * month before or after takes it and brings its month into view; the bar
 * and the sidebar take none.
 */
static void
test_places(void)
{
	const struct cal_cell *cell;
	struct kl_rect rect;
	uint32_t before;
	uint32_t after;
	size_t count;
	size_t x;
	size_t y;
	int found;

	/* The week: Thursday the 31st, low in its column. */
	test_view.mode = CAL_MODE_WEEK;
	test_settle();
	cell = test_cell(2026, 12, 31, 1);
	if (cell == NULL) {
		test_expect("week-cell", 0);
		return;
	}

	/* A column is no cell the window draws alone. */
	found = cal_view_cell_at(&test_view, (double)cell->rect.x + 20.0, (double)cell->rect.y + 200.0, &rect);
	test_expect("week-cell-at", found == 0);

	/* The column under a finger's drag shows the target's ring at its edge. */
	x = (size_t)cell->rect.x + 3U;
	y = (size_t)cell->rect.y + (size_t)cell->rect.height / 2U;
	before = test_pixels[y * TEST_WIDTH + x];
	rect = cell->rect;
	found = cal_view_drag_begin(&test_view, (double)test_source(2)->rect.x + 20.0, (double)test_source(2)->rect.y + 20.0);
	test_expect("week-drag-begin", found == 1);
	(void)cal_view_drag_move(&test_view, (double)rect.x + 40.0, (double)rect.y + 300.0);
	test_frame();
	after = test_pixels[y * TEST_WIDTH + x];
	test_expect("week-mark", before != after);
	(void)cal_view_drag_end(&test_view, (double)rect.x + 40.0, (double)rect.y + 300.0, test_now, 0);
	test_frame();
	test_frame();
	test_expect("week-count", test_count() == 2U);
	test_expect("week-event", test_event_on(1, CAL_STUDY, 2026, 12, 31));
	test_editor_cancel();

	/* A memo dropped on a column is kept on its day too. */
	test_log_clear();
	kl_text_area_set(&test_view.memo, "note");
	cell = test_cell(2027, 1, 1, 1);
	if (cell != NULL) {
		test_drag_mouse(CAL_DRAG_MEMO, (double)cell->rect.x + 30.0, (double)cell->rect.y + 100.0);
		test_expect("week-memo", test_log_has("MEMO date=2027-01-01 length=4\n"));
	} else {
		test_expect("week-memo-cell", 0);
	}
	test_settle();

	/* The day (the 1st chosen by the memo): anywhere in its column. */
	test_view.mode = CAL_MODE_DAY;
	test_settle();
	cell = test_cell(2027, 1, 1, 1);
	count = test_count();
	test_drop_on(3, cell);
	test_expect("day-count", test_count() == count + 1U);
	test_expect("day-event", test_event_on((long)count, CAL_FAMILY, 2027, 1, 1));
	test_editor_cancel();

	/* A grey day of the month before, its own month out of view: the months move to it. */
	test_view.mode = CAL_MODE_MONTH;
	cal_view_action(&test_view, CAL_ACTION_TODAY, test_now);
	test_settle();
	cell = test_cell(2026, 11, 30, 0);
	if (cell == NULL) {
		test_expect("grey-before-cell", 0);
		return;
	}
	test_expect("grey-before-real", test_cell(2026, 11, 30, 1) == NULL);
	found = cal_view_cell_at(&test_view, (double)cell->rect.x + 20.0, (double)cell->rect.y + 40.0, &rect);
	test_expect("grey-cell-at", found == 0);
	count = test_count();
	test_drop_on(0, cell);
	test_expect("grey-before-count", test_count() == count + 1U);
	test_expect("grey-before-event", test_event_on((long)count, CAL_WORK, 2026, 11, 30));
	test_settle();
	test_expect("grey-before-view", test_cell(2026, 11, 30, 1) != NULL);
	test_editor_cancel();

	/* A grey day of the month after. */
	cal_view_action(&test_view, CAL_ACTION_TODAY, test_now);
	test_settle();
	cell = test_cell(2027, 1, 2, 0);
	count = test_count();
	test_drop_on(0, cell);
	test_expect("grey-after-count", test_count() == count + 1U);
	test_expect("grey-after-event", test_event_on((long)count, CAL_WORK, 2027, 1, 2));
	test_settle();
	test_expect("grey-after-view", test_cell(2027, 1, 2, 1) != NULL);
	test_editor_cancel();

	/* The bar and the sidebar take nothing. */
	test_log_clear();
	count = test_count();
	test_drag_mouse(0, 600.0, 30.0);
	test_drag_mouse(0, 100.0, 400.0);
	test_expect("outside-count", test_count() == count);
	test_expect("outside-log", !test_log_has("DROP"));
	test_settle();
}

/* A kind whose calendar is hidden: it is shown again. */
static void
test_hidden(void)
{
	const struct cal_cell *cell;
	size_t count;

	cal_view_action(&test_view, CAL_ACTION_TODAY, test_now);
	test_view.hidden = 1U << CAL_PERSONAL;
	test_settle();
	test_log_clear();
	cell = test_cell(2026, 12, 29, 1);
	count = test_count();
	test_drop_on(1, cell);
	test_expect("hidden-count", test_count() == count + 1U);
	test_expect("hidden-shown", test_view.hidden == 0U);
	test_expect("hidden-log", test_log_has("LIST Personal shown=1\n"));
	test_editor_cancel();
}

/* A folder that cannot be written: nothing is added, and the event is open unsaved. */
static void
test_unwritable(void)
{
	const struct cal_cell *cell;
	char path[1024];
	size_t count;
	int status;

	cal_view_action(&test_view, CAL_ACTION_TODAY, test_now);
	test_view.hidden = 1U << CAL_STUDY;
	test_settle();
	(void)snprintf(path, sizeof(path), "%s/Study", test_folder);
	status = chmod(path, 0500);
	test_expect("unwritable-chmod", status == 0);
	test_log_clear();
	cell = test_cell(2026, 12, 29, 1);
	count = test_count();
	test_drop_on(2, cell);
	(void)chmod(path, 0700);
	test_expect("unwritable-count", test_count() == count);
	test_expect("unwritable-added", test_log_has("EVENT added index=-1 list=Study date=2026-12-29 all_day=1 start=540 end=600 error=13\n"));
	test_expect("unwritable-new", test_log_has("EDIT new list=Study\n"));
	test_expect("unwritable-editor", test_view.editing && test_view.edit_index == -1);
	test_expect("unwritable-fields", test_view.edit.all_day && test_view.edit.list == CAL_STUDY && test_view.edit.date.day == 29);
	test_expect("unwritable-title", strcmp(test_view.edit_title.text, "New Study Event") == 0);
	test_expect("unwritable-notice", strcmp(test_view.notice, "The event could not be kept.") == 0);
	test_expect("unwritable-hidden", test_view.hidden == (1U << CAL_STUDY));
	test_expect("unwritable-focus", !test_view.edit_focus);
	test_editor_cancel();
	test_view.hidden = 0U;
}

/*
 * The store read again: the events are still of the whole day, and one
 * turned into hours starts at 9 and ends at 10.
 */
static void
test_reopen(void)
{
	const struct cal_item *item;
	const struct cal_cell *cell;
	size_t count;
	size_t index;
	int all;
	int error;

	/* Read again from its files. */
	count = test_count();
	cal_store_close();
	error = cal_store_open(test_folder);
	test_expect("reopen-open", error == 0);
	test_expect("reopen-count", test_count() == count);
	all = 1;
	for (index = 0; index < test_count(); index++) {
		item = test_item(index);
		if (!item->memo && !item->all_day)
			all = 0;
	}
	test_expect("reopen-all-day", all);

	/* The event of the 28th, opened from its pill. */
	cal_view_action(&test_view, CAL_ACTION_TODAY, test_now);
	test_settle();
	cell = test_cell(2026, 12, 28, 1);
	if (cell == NULL) {
		test_expect("reopen-cell", 0);
		return;
	}
	test_click(cell->rect.x + cell->rect.width / 2, cell->rect.y + 39);
	test_now += 150000U;
	(void)kl_ui_pointer_button(test_ui, 1, test_now);
	(void)kl_ui_pointer_button(test_ui, 0, test_now + 50000U);
	test_frame();
	test_settle();
	test_expect("reopen-open-editor", test_view.editing && test_view.edit_index >= 0);
	test_expect("reopen-from", strcmp(test_view.edit_start.text, "09:00") == 0);
	test_expect("reopen-to", strcmp(test_view.edit_end.text, "10:00") == 0);

	/* The whole day turned off and saved. */
	test_click(TEST_SWITCH_X, TEST_SWITCH_Y);
	test_expect("reopen-switch", !test_view.edit.all_day);
	test_settle();
	test_log_clear();
	test_click(TEST_SAVE_X, TEST_BUTTON_Y);
	test_expect("reopen-saved", test_log_has("date=2026-12-28 all_day=0 start=540 end=600 error=0\n"));
	for (index = 0; index < test_count(); index++) {
		item = test_item(index);
		if (!item->memo && item->date.day == 28 && item->date.month == 12)
			break;
	}
	test_expect("reopen-file", test_file_has(test_item(index), "DTSTART:20261228T090000\r\n"));
	test_expect("reopen-file-end", test_file_has(test_item(index), "DTEND:20261228T100000\r\n"));
	test_settle();
}

/* Today from beyond the months shown brings them back around it. */
static void
test_today(void)
{
	test_view.first_month.year = 2024;
	test_view.first_month.month = 1;
	test_settle();
	test_expect("today-away", test_cell(2026, 12, 29, 1) == NULL);
	cal_view_action(&test_view, CAL_ACTION_TODAY, test_now);
	test_settle();
	test_expect("today-back", test_cell(2026, 12, 29, 1) != NULL);
	test_expect("today-first", test_view.first_month.year == 2026 && test_view.first_month.month == 6 && test_view.first_month.day == 1);
}
