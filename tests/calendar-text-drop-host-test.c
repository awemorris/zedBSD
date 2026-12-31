/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drives Calendar's view (userland/desktop/calendar/view.c) on the host as
 * its window would and checks what a text dropped from another window does:
 * an event on the day dropped on, or on the day the text names, kept at once
 * with the whole text as its details and opened in the editor, or opened
 * unsaved when the text names no day.  It checks too that nothing of an event
 * is lost: the details another program wrote stay byte for byte when only
 * the title is changed, the part of long details not shown stays when the
 * shown part is changed, and a failed save leaves the file as it was.
 *
 *     calendar-text-drop-host-test FONT FALLBACK FOLDER
 *
 * Today is fixed at 2026-12-29.  Prints a line for each check that fails;
 * the last line is "calendar-text-drop-host-test: PASS" or "... FAIL (n)".
 */

#include "userland/desktop/calendar/calendar.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The window's size, and a window too narrow for the panel. */
#define TEST_WIDTH		1280
#define TEST_HEIGHT		800
#define TEST_NARROW_WIDTH	900

/* The editor's buttons in the panel. */
#define TEST_SAVE_X		1226
#define TEST_CANCEL_X		(TEST_SAVE_X - 78)
#define TEST_DELETE_X		(TEST_SAVE_X - 192)
#define TEST_BUTTON_Y		770

/* The widget ids of view.c's title, date and details. */
#define TEST_ID_TITLE		17U
#define TEST_ID_DATE		28U
#define TEST_ID_TEXT		29U

/* The keys used: the letter A, and the digits and the minus of a date. */
#define TEST_KEY_A		30U
#define TEST_KEY_1		2U
#define TEST_KEY_0		11U
#define TEST_KEY_MINUS		12U

/* The longest description of the other program's file, and the room of a file read. */
#define TEST_LONG		20000U
#define TEST_FILE_ROOM		131072U

/* The text of the drops of a whole event. */
#define TEST_MEETING		"1/8 14:00-15:30 会議\n場所: 本社"
#define TEST_MEETING_TITLE	"1/8 14:00-15:30 会議"

/* The log the view wrote, for the checks. */
static char test_log[65536];
static size_t test_log_length;

/* The checks that failed. */
static unsigned test_failures;

/* The frame's time. */
static uint64_t test_now = 1000000000U;

/* What the view draws into: the wide canvas, or a narrow one on the same pixels. */
static struct kl_canvas test_canvas;
static struct kl_canvas test_small;
static struct kl_style test_style;
static struct kl_text test_text;
static struct kl_ui *test_ui;
static struct cal_view test_view;
static uint32_t *test_pixels;
static const char *test_folder;
static int test_width = TEST_WIDTH;
static struct cal_date test_today;

int main(int argc, char **argv);
static void test_frame(void);
static void test_settle(void);
static void test_click(int x, int y);
static void test_key(uint32_t code);
static void test_type(const char *words);
static void test_expect(const char *name, int ok);
static void test_log_clear(void);
static int test_log_has(const char *words);
static const struct cal_cell *test_cell(int year, int month, int day);
static int test_drop_at(const char *text, size_t length, double x, double y);
static int test_drop_cell(const char *text, const struct cal_cell *cell);
static int test_drop_outside(const char *text);
static void test_clear_store(void);
static size_t test_count(void);
static const struct cal_item *test_item(size_t index);
static void test_reopen(void);
static void test_item_path(const struct cal_item *item, char *path, size_t size);
static size_t test_read(const char *path, char *text, size_t size);
static void test_write(const char *path, const char *text, size_t length);
static int test_day_is(const struct cal_date *date, int year, int month, int day);
static int test_folds_whole(const char *text);
static size_t test_description(const char *file, char *out, size_t size);
static void test_open_day(int year, int month, int day);
static void test_on_day(void);
static void test_outside(void);
static void test_marks(void);
static void test_no_date(void);
static void test_places(void);
static void test_changed_editor(void);
static void test_long_words(void);
static void test_other_program(void);
static void test_failures_kept(void);
static void test_odd_texts(void);
static void test_bad_dates(void);
static void test_old_day(void);
static void test_narrow(void);

/*
 * Opens a fresh store and view, then runs each check.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The fonts and the folder. */
	if (argc != 4) {
		fprintf(stderr, "usage: calendar-text-drop-host-test FONT FALLBACK FOLDER\n");
		return 2;
	}
	test_folder = argv[3];

	/* The fonts. */
	kl_text_companions("userland/desktop/fonts/mahora/Mahora-Bold.ttf", "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	error = kl_text_open(&test_text, argv[1], argv[2]);
	if (error != 0)
		return 2;

	/* The canvases, the input and the style. */
	test_pixels = calloc((size_t)TEST_WIDTH * TEST_HEIGHT, sizeof(test_pixels[0]));
	if (test_pixels == NULL)
		return 2;
	error = kl_canvas_init(&test_canvas, test_pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0)
		return 2;
	error = kl_canvas_init(&test_small, test_pixels, TEST_WIDTH, TEST_NARROW_WIDTH, TEST_HEIGHT);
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
	test_today.year = 2026;
	test_today.month = 12;
	test_today.day = 29;
	error = cal_view_init(&test_view, &test_today, test_now);
	if (error != 0)
		return 2;
	test_settle();

	/* The checks, each on an empty store. */
	test_on_day();
	test_outside();
	test_marks();
	test_no_date();
	test_places();
	test_changed_editor();
	test_long_words();
	test_other_program();
	test_failures_kept();
	test_odd_texts();
	test_bad_dates();
	test_old_day();
	test_narrow();

	/* Everything goes. */
	cal_view_release(&test_view);
	cal_store_close();
	kl_ui_destroy(test_ui);
	kl_canvas_release(&test_small);
	kl_canvas_release(&test_canvas);
	free(test_pixels);
	kl_text_close(&test_text);

	/* The result. */
	if (test_failures != 0U) {
		printf("calendar-text-drop-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded. */
	printf("calendar-text-drop-host-test: PASS\n");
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

/* Draws one frame of the view as the window does, again when the view asks. */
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
		cal_view_draw(&test_view, test_ui, &test_style, test_width, TEST_HEIGHT, test_now);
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

/* A key pressed and let go. */
static void
test_key(
	uint32_t code)
{
	test_now += 100000U;
	(void)kl_ui_key(test_ui, code, 1, 0U);
	test_frame();
	(void)kl_ui_key(test_ui, code, 0, 0U);
	test_frame();
}

/* Digits and minus signs typed. */
static void
test_type(
	const char *words)
{
	size_t i;

	for (i = 0; words[i] != '\0'; i++) {
		if (words[i] == '-')
			test_key(TEST_KEY_MINUS);
		else if (words[i] == '0')
			test_key(TEST_KEY_0);
		else
			test_key(TEST_KEY_1 + (uint32_t)(words[i] - '1'));
	}
}

/* Counts and names a check that does not hold. */
static void
test_expect(
	const char *name,
	int ok)
{
	if (ok)
		return;
	printf("FAIL %s\n%.2000s", name, test_log);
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

/* The cell of the last frame of a day, of its month, NULL when none. */
static const struct cal_cell *
test_cell(
	int year,
	int month,
	int day)
{
	const struct cal_cell *cell;
	size_t i;

	for (i = 0; i < test_view.cell_count; i++) {
		cell = &test_view.cells[i];
		if (cell->date.year == year && cell->date.month == month && cell->date.day == day && cell->inside)
			return cell;
	}
	return NULL;
}

/* A text dragged to a point and dropped there as the window does it: 1 when taken. */
static int
test_drop_at(
	const char *text,
	size_t length,
	double x,
	double y)
{
	unsigned state;
	int taken;

	test_now += 2000000U;
	state = cal_view_text_over(&test_view, x, y);
	test_frame();
	if ((state & CAL_TEXT_TAKEN) == 0U) {
		cal_view_text_leave(&test_view);
		test_frame();
		return 0;
	}
	taken = cal_view_text_drop(&test_view, text, length, &test_today, 0, test_now);
	test_expect("over-gone", test_view.text_over == 0);
	test_settle();
	return taken;
}

/* A text dropped on the middle of a cell. */
static int
test_drop_cell(
	const char *text,
	const struct cal_cell *cell)
{
	if (cell == NULL) {
		test_expect("drop-cell", 0);
		return 0;
	}
	return test_drop_at(text, strlen(text), (double)cell->rect.x + (double)cell->rect.width / 2.0, (double)cell->rect.y + (double)cell->rect.height / 2.0);
}

/* A text dropped on the sidebar, off every day. */
static int
test_drop_outside(
	const char *text)
{
	return test_drop_at(text, strlen(text), 40.0, 300.0);
}

/* Closes the editor, empties the store and shows today's month. */
static void
test_clear_store(void)
{
	size_t count;
	int error;

	test_view.editing = 0;
	test_view.mode = CAL_MODE_MONTH;
	test_view.hidden = 0U;
	kl_ui_clear_focus(test_ui);
	for (;;) {
		count = test_count();
		if (count == 0U)
			break;
		error = cal_store_delete(0);
		test_expect("clear", error == 0);
		if (error != 0)
			break;
	}
	cal_view_action(&test_view, CAL_ACTION_TODAY, test_now);
	test_settle();
	test_view.notice[0] = '\0';
	test_log_clear();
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

/* Reads the store's files again, as the program does when it starts. */
static void
test_reopen(void)
{
	int error;

	cal_store_close();
	error = cal_store_open(test_folder);
	test_expect("reopen", error == 0);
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

/* A whole file into a room, with a NUL; its length, 0 when not read. */
static size_t
test_read(
	const char *path,
	char *text,
	size_t size)
{
	FILE *file;
	size_t length;

	text[0] = '\0';
	file = fopen(path, "rb");
	if (file == NULL)
		return 0U;
	length = fread(text, 1U, size - 1U, file);
	fclose(file);
	text[length] = '\0';
	return length;
}

/* Writes a whole file. */
static void
test_write(
	const char *path,
	const char *text,
	size_t length)
{
	FILE *file;
	size_t written;

	file = fopen(path, "wb");
	if (file == NULL) {
		test_expect("write", 0);
		return;
	}
	written = fwrite(text, 1U, length, file);
	test_expect("write-whole", written == length);
	fclose(file);
}

/* Whether a day is one. */
static int
test_day_is(
	const struct cal_date *date,
	int year,
	int month,
	int day)
{
	return date->year == year && date->month == month && date->day == day;
}

/* Whether every line of a file's text is at most 75 bytes and no fold falls within a character. */
static int
test_folds_whole(
	const char *text)
{
	const char *line;
	const char *end;
	size_t length;
	int whole;

	whole = 1;
	for (line = text; *line != '\0'; line = end + 1) {
		end = strchr(line, '\n');
		if (end == NULL)
			break;
		length = (size_t)(end - line);
		if (length > 0U && line[length - 1U] == '\r')
			length--;
		if (length > 75U)
			whole = 0;
		if (line[0] == ' ' && ((unsigned char)line[1] & 0xc0U) == 0x80U)
			whole = 0;
	}
	return whole;
}

/* The DESCRIPTION of an event's component in a file's text, its folds with it; its length. */
static size_t
test_description(
	const char *file,
	char *out,
	size_t size)
{
	const char *start;
	const char *end;
	size_t length;

	out[0] = '\0';
	start = strstr(file, "\nDESCRIPTION:");
	if (start == NULL)
		return 0U;
	start++;
	end = strchr(start, '\n');
	while (end != NULL && (end[1] == ' ' || end[1] == '\t'))
		end = strchr(end + 1, '\n');
	if (end == NULL)
		return 0U;
	length = (size_t)(end + 1 - start);
	if (length >= size)
		return 0U;
	memcpy(out, start, length);
	out[length] = '\0';
	return length;
}

/* Opens the editor on the first event of a day from the day's list. */
static void
test_open_day(
	int year,
	int month,
	int day)
{
	struct kl_rect column;

	test_view.editing = 0;
	test_view.mode = CAL_MODE_DAY;
	test_view.selected.year = year;
	test_view.selected.month = month;
	test_view.selected.day = day;
	test_settle();
	if (test_view.cell_count == 0U) {
		test_expect("open-column", 0);
		return;
	}
	column = test_view.cells[0].rect;
	test_click(column.x + 60, column.y + 55);
	test_settle();
	test_expect("open-editor", test_view.editing && test_view.edit_index == 0);
}

/*
 * Dropped on a day of the month, a text makes that day's event with the time
 * it names (the day it names is not used), the first line as the title and
 * the whole text as the details, kept at once and open in the editor without
 * the keyboard.  A text without a time makes an event of the whole day.
 */
static void
test_on_day(void)
{
	const struct cal_item *item;
	char path[1024];
	char file[4096];
	int taken;

	test_clear_store();
	taken = test_drop_cell(TEST_MEETING, test_cell(2026, 12, 30));
	test_expect("day-taken", taken == 1);
	test_expect("day-count", test_count() == 1U);
	item = test_item(0);
	test_expect("day-item", item != NULL && test_day_is(&item->date, 2026, 12, 30) && !item->all_day && item->start == 14 * 60 && item->end == 15 * 60 + 30 && item->list == CAL_WORK);
	test_expect("day-title", item != NULL && strcmp(item->title, TEST_MEETING_TITLE) == 0);
	test_expect("day-words", item != NULL && item->text != NULL && strcmp(item->text, TEST_MEETING) == 0);
	test_expect("day-log", test_log_has("DND drop cell=1 date=1 time=1 cut=0\n"));
	test_expect("day-log-added", test_log_has("EVENT added index=0 list=Work date=2026-12-30 all_day=0 start=840 end=930 error=0\n"));
	test_expect("day-editor", test_view.editing && test_view.edit_index == 0 && !test_view.edit_changed && !test_view.edit_text_changed);
	test_expect("day-fields", strcmp(test_view.edit_date.text, "2026-12-30") == 0 && strcmp(test_view.edit_start.text, "14:00") == 0 && strcmp(test_view.edit_end.text, "15:30") == 0);
	test_expect("day-area", strcmp(test_view.edit_text.text, TEST_MEETING) == 0);
	test_expect("day-no-focus", !kl_ui_has_focus(test_ui, TEST_ID_TITLE, 0U) && !kl_ui_has_focus(test_ui, TEST_ID_DATE, 0U));
	if (item == NULL)
		return;
	test_item_path(item, path, sizeof(path));
	(void)test_read(path, file, sizeof(file));
	test_expect("day-file-words", strstr(file, "DESCRIPTION:1/8 14:00-15:30 ") != NULL);

	/* The same after the files are read again. */
	test_reopen();
	item = test_item(0);
	test_expect("day-again", item != NULL && item->text != NULL && strcmp(item->text, TEST_MEETING) == 0 && item->start == 14 * 60);

	/* Cancel keeps it; a text without a time makes a whole day, a CR LF one line end. */
	test_click(TEST_CANCEL_X, TEST_BUTTON_Y);
	test_expect("day-cancel", !test_view.editing && test_count() == 1U);
	test_settle();
	test_log_clear();
	taken = test_drop_cell("notes\r\nof the team", test_cell(2026, 12, 31));
	item = test_item(1);
	test_expect("day-all", taken == 1 && item != NULL && item->all_day && item->start == 9 * 60 && item->end == 10 * 60 && test_day_is(&item->date, 2026, 12, 31));
	test_expect("day-all-words", item != NULL && item->text != NULL && strcmp(item->text, "notes\nof the team") == 0 && strcmp(item->title, "notes") == 0);
}

/*
 * Dropped off every day, a text makes the event of the day it names, chosen
 * and brought into view, a day a year ahead too.
 */
static void
test_outside(void)
{
	const struct cal_item *item;
	int taken;

	test_clear_store();
	taken = test_drop_outside(TEST_MEETING);
	item = test_item(0);
	test_expect("outside-item", taken == 1 && item != NULL && test_day_is(&item->date, 2027, 1, 8) && item->start == 14 * 60);
	test_expect("outside-selected", test_day_is(&test_view.selected, 2027, 1, 8));
	test_expect("outside-seen", test_cell(2027, 1, 8) != NULL);
	test_expect("outside-log", test_log_has("DND drop cell=0 date=1 time=1 cut=0\n"));
	test_expect("outside-editor", test_view.editing && test_view.edit_index == 0);

	/* Past the thirteen months of the scroll. */
	test_clear_store();
	taken = test_drop_outside("2028-03-05 festival");
	item = test_item(0);
	test_expect("far-item", taken == 1 && item != NULL && test_day_is(&item->date, 2028, 3, 5) && item->all_day);
	test_expect("far-seen", test_cell(2028, 3, 5) != NULL);
}

/*
 * While a text is over the window, a day is marked, and off the days words at
 * the bottom of the months say what a drop does; both go when it leaves.
 */
static void
test_marks(void)
{
	const struct cal_cell *cell;
	struct kl_rect rect;
	struct kl_glass_panel panels[4];
	size_t count;
	size_t x;
	size_t y;
	size_t i;
	uint32_t before;
	uint32_t after;
	uint32_t row[200];
	unsigned state;
	int differs;

	test_clear_store();
	cell = test_cell(2026, 12, 30);
	if (cell == NULL) {
		test_expect("mark-cell", 0);
		return;
	}
	rect = cell->rect;

	/* The ring at the cell's edge. */
	x = (size_t)rect.x + 3U;
	y = (size_t)rect.y + (size_t)rect.height / 2U;
	before = test_pixels[y * TEST_WIDTH + x];
	state = cal_view_text_over(&test_view, (double)rect.x + 30.0, (double)rect.y + 30.0);
	test_expect("mark-bits", state == (CAL_TEXT_TAKEN | CAL_TEXT_REDRAW));
	test_frame();
	after = test_pixels[y * TEST_WIDTH + x];
	test_expect("mark-drawn", before != after);
	state = cal_view_text_over(&test_view, (double)rect.x + 40.0, (double)rect.y + 40.0);
	test_expect("mark-same", state == CAL_TEXT_TAKEN);
	cal_view_text_leave(&test_view);
	test_frame();
	test_expect("mark-gone", test_pixels[y * TEST_WIDTH + x] == before);

	/* The words off the days: a row of the months' card at its bottom. */
	count = cal_view_panels(&test_view, TEST_WIDTH, TEST_HEIGHT, panels, 4U);
	test_expect("mark-panels", count >= 2U);
	if (count < 2U)
		return;
	y = (size_t)(panels[1].y + (int)panels[1].height - 16 - 16);
	x = (size_t)(panels[1].x + (int)panels[1].width / 2 - 100);
	for (i = 0; i < 200U; i++)
		row[i] = test_pixels[y * TEST_WIDTH + x + i];
	state = cal_view_text_over(&test_view, 40.0, 300.0);
	test_expect("chip-bits", (state & CAL_TEXT_TAKEN) != 0U);
	test_frame();
	differs = 0;
	for (i = 0; i < 200U; i++) {
		if (row[i] != test_pixels[y * TEST_WIDTH + x + i])
			differs = 1;
	}
	test_expect("chip-drawn", differs);
	cal_view_text_leave(&test_view);
	test_frame();
}

/*
 * A text naming no day opens an event of today unsaved, its time read, the
 * date field taking the keyboard: a date typed and Save keeps it, Cancel
 * keeps nothing.
 */
static void
test_no_date(void)
{
	const struct cal_item *item;
	int taken;

	test_clear_store();
	taken = test_drop_outside("lunch at 12:30");
	test_expect("none-taken", taken == 1);
	test_expect("none-count", test_count() == 0U);
	test_expect("none-editor", test_view.editing && test_view.edit_index == -1 && test_view.edit_changed);
	test_expect("none-date", strcmp(test_view.edit_date.text, "2026-12-29") == 0);
	test_expect("none-time", !test_view.edit.all_day && strcmp(test_view.edit_start.text, "12:30") == 0 && strcmp(test_view.edit_end.text, "13:30") == 0);
	test_expect("none-selected", test_day_is(&test_view.selected, 2026, 12, 29));
	test_expect("none-focus", kl_ui_has_focus(test_ui, TEST_ID_DATE, 0U));
	test_expect("none-notice", strcmp(test_view.notice, "No date was found in the text. Set the date and save.") == 0);
	test_expect("none-log", test_log_has("EDIT text list=Work\n"));

	/* The date typed over, then Save. */
	test_type("2027-02-03");
	test_expect("none-typed", strcmp(test_view.edit_date.text, "2027-02-03") == 0);
	test_click(TEST_SAVE_X, TEST_BUTTON_Y);
	item = test_item(0);
	test_expect("none-saved", test_count() == 1U && item != NULL && test_day_is(&item->date, 2027, 2, 3) && item->start == 12 * 60 + 30);
	test_expect("none-words", item != NULL && item->text != NULL && strcmp(item->text, "lunch at 12:30") == 0);
	test_expect("none-closed", !test_view.editing && test_day_is(&test_view.selected, 2027, 2, 3));
	test_settle();
	test_expect("none-seen", test_cell(2027, 2, 3) != NULL);

	/* Again, cancelled. */
	test_clear_store();
	taken = test_drop_outside("team dinner");
	test_expect("cancel-taken", taken == 1 && test_view.editing && test_view.edit.all_day);
	test_click(TEST_CANCEL_X, TEST_BUTTON_Y);
	test_expect("cancel-nothing", !test_view.editing && test_count() == 0U);
}

/* The week's and the day's columns take a text, and a grey day of the month before or after. */
static void
test_places(void)
{
	const struct cal_cell *cell;
	const struct cal_item *item;
	struct cal_date grey;
	struct kl_rect rect;
	size_t i;
	int taken;

	test_clear_store();
	test_view.mode = CAL_MODE_WEEK;
	test_settle();
	taken = test_drop_cell("review 10:00", test_cell(2026, 12, 31));
	item = test_item(0);
	test_expect("week", taken == 1 && item != NULL && test_day_is(&item->date, 2026, 12, 31) && item->start == 10 * 60);

	test_clear_store();
	test_view.mode = CAL_MODE_DAY;
	test_settle();
	taken = test_drop_cell("review", test_cell(2026, 12, 29));
	item = test_item(0);
	test_expect("day-view", taken == 1 && item != NULL && test_day_is(&item->date, 2026, 12, 29) && item->all_day);

	/* A grey day of December's block. */
	test_clear_store();
	cell = NULL;
	for (i = 0; i < test_view.cell_count; i++) {
		if (!test_view.cells[i].inside && test_view.cells[i].date.month == 11 && test_view.cells[i].rect.y > 120) {
			cell = &test_view.cells[i];
			break;
		}
	}
	if (cell == NULL) {
		for (i = 0; i < test_view.cell_count; i++) {
			if (!test_view.cells[i].inside && test_view.cells[i].rect.y > 120) {
				cell = &test_view.cells[i];
				break;
			}
		}
	}
	if (cell == NULL) {
		test_expect("grey-cell", 0);
		return;
	}
	rect = cell->rect;
	grey = cell->date;
	taken = test_drop_at("grey", 4U, (double)rect.x + 20.0, (double)rect.y + 20.0);
	item = test_item(0);
	test_expect("grey", taken == 1 && item != NULL && cal_same_day(&item->date, &grey));
	test_expect("grey-seen", test_cell(grey.year, grey.month, grey.day) != NULL);
}

/*
 * A text is not taken over an editor with changes, which keeps them; an
 * editor with none is closed and the new event opened.
 */
static void
test_changed_editor(void)
{
	int taken;
	unsigned state;

	test_clear_store();
	taken = test_drop_cell("first", test_cell(2026, 12, 30));
	test_expect("change-first", taken == 1 && test_count() == 1U);

	/* Untouched: a second text replaces it. */
	taken = test_drop_cell("second", test_cell(2026, 12, 31));
	test_expect("change-replaced", taken == 1 && test_count() == 2U && strcmp(test_view.edit_title.text, "second") == 0);

	/* A letter typed into the title: the next is not taken. */
	kl_ui_set_focus(test_ui, TEST_ID_TITLE, 0U);
	test_key(TEST_KEY_A);
	test_expect("change-marked", test_view.edit_changed);
	state = cal_view_text_over(&test_view, 40.0, 300.0);
	test_expect("change-refused-over", (state & CAL_TEXT_TAKEN) == 0U);
	taken = test_drop_outside("third");
	test_expect("change-refused", taken == 0 && test_count() == 2U && test_view.edit_index == 1);

	/* The details typed into count as a change too. */
	test_clear_store();
	(void)test_drop_cell("first", test_cell(2026, 12, 30));
	kl_ui_set_focus(test_ui, TEST_ID_TEXT, 0U);
	test_key(TEST_KEY_A);
	test_expect("change-details", test_view.edit_changed && test_view.edit_text_changed);
	taken = test_drop_outside("third");
	test_expect("change-details-refused", taken == 0 && test_count() == 1U);
}

/*
 * Details of 8,191 bytes with the characters iCalendar escapes, line ends
 * and Japanese come back the same, no fold within a character.
 */
static void
test_long_words(void)
{
	static const char unit[] = "a;b,c\\d\n日本語の詳細 ";
	static char words[8192];
	static char file[TEST_FILE_ROOM];
	const struct cal_item *item;
	char path[1024];
	size_t at;
	size_t step;
	int taken;

	test_clear_store();
	(void)snprintf(words, sizeof(words), "1/8 long\n");
	at = strlen(words);
	step = strlen(unit);
	while (at + step <= 8191U) {
		memcpy(words + at, unit, step);
		at += step;
	}
	while (at < 8191U)
		words[at++] = 'x';
	words[at] = '\0';

	taken = test_drop_outside(words);
	test_expect("long-taken", taken == 1 && test_count() == 1U);
	test_expect("long-log", test_log_has("cut=0\n"));
	test_reopen();
	item = test_item(0);
	test_expect("long-same", item != NULL && item->text != NULL && strlen(item->text) == 8191U && strcmp(item->text, words) == 0);
	if (item == NULL)
		return;
	test_item_path(item, path, sizeof(path));
	(void)test_read(path, file, sizeof(file));
	test_expect("long-folds", test_folds_whole(file));
}

/*
 * An event another program wrote with 20,000 bytes of details, an alarm with
 * its own UID and details after them: only the start is shown; a title change
 * leaves the details byte for byte; a letter put at their start keeps every
 * byte after the part shown.
 */
static void
test_other_program(void)
{
	static char details[TEST_LONG + 1U];
	static char file[TEST_FILE_ROOM];
	static char after[TEST_FILE_ROOM];
	static char old_block[TEST_FILE_ROOM];
	static char new_block[TEST_FILE_ROOM];
	static char expected[TEST_LONG + 2U];
	const struct cal_item *item;
	char path[1024];
	size_t length;
	size_t at;
	size_t i;

	/* The details: ASCII, then a three-byte character across byte 8,191. */
	test_clear_store();
	for (i = 0; i < 8189U; i++)
		details[i] = (char)('a' + i % 26);
	memcpy(details + 8189, "あ", 3U);
	for (i = 8192U; i + 3U <= TEST_LONG; i += 3U)
		memcpy(details + i, "い", 3U);
	details[i] = '\0';

	/* The file, its details folded every 70 bytes at a character's start. */
	length = (size_t)snprintf(file, sizeof(file), "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:other-uid\r\nDTSTART;VALUE=DATE:20261230\r\nSUMMARY:Other\r\nDESCRIPTION:");
	at = 0;
	while (details[at] != '\0') {
		size_t part;

		part = strlen(details + at);
		if (part > 60U) {
			part = 60U;
			while (((unsigned char)details[at + part] & 0xc0U) == 0x80U)
				part--;
		}
		memcpy(file + length, details + at, part);
		length += part;
		at += part;
		if (details[at] != '\0') {
			memcpy(file + length, "\r\n ", 3U);
			length += 3U;
		}
	}
	length += (size_t)snprintf(file + length, sizeof(file) - length, "\r\nBEGIN:VALARM\r\nUID:alarm-uid\r\nACTION:DISPLAY\r\nDESCRIPTION:Reminder\r\nTRIGGER:-PT10M\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
	(void)snprintf(path, sizeof(path), "%s/Work/other-uid.ics", test_folder);
	test_write(path, file, length);
	test_reopen();
	item = test_item(0);
	test_expect("other-read", item != NULL && item->text != NULL && strcmp(item->text, details) == 0 && strcmp(item->uid, "other-uid") == 0);
	(void)test_description(file, old_block, sizeof(old_block));

	/* Opened: the start shown, with a word of it. */
	test_open_day(2026, 12, 30);
	test_expect("other-rest", test_view.edit_text_rest == 8189U && test_view.edit_text.length == 8189U);
	test_expect("other-notice", strcmp(test_view.notice, "Only the start of the details is shown.") == 0);

	/* The title changed alone. */
	kl_ui_set_focus(test_ui, TEST_ID_TITLE, 0U);
	test_view.edit_title.caret = test_view.edit_title.length;
	test_view.edit_title.anchor = test_view.edit_title.length;
	test_key(TEST_KEY_A);
	test_click(TEST_SAVE_X, TEST_BUTTON_Y);
	test_expect("other-saved", !test_view.editing);
	(void)test_read(path, after, sizeof(after));
	(void)test_description(after, new_block, sizeof(new_block));
	test_expect("other-kept-bytes", old_block[0] != '\0' && strcmp(old_block, new_block) == 0);
	test_expect("other-title", strstr(after, "SUMMARY:Othera\r\n") != NULL);
	test_expect("other-alarm", strstr(after, "UID:alarm-uid\r\n") != NULL && strstr(after, "DESCRIPTION:Reminder\r\n") != NULL);
	test_reopen();
	item = test_item(0);
	test_expect("other-one", test_count() == 1U && item != NULL && strcmp(item->uid, "other-uid") == 0 && strcmp(item->file, "other-uid.ics") == 0);
	test_expect("other-kept", item != NULL && item->text != NULL && strcmp(item->text, details) == 0);

	/* A letter at the start of the details. */
	test_open_day(2026, 12, 30);
	kl_ui_set_focus(test_ui, TEST_ID_TEXT, 0U);
	test_view.edit_text.caret = 0U;
	test_view.edit_text.anchor = 0U;
	test_key(TEST_KEY_A);
	test_expect("other-typed", test_view.edit_text_changed && test_view.edit_text.length == 8190U);
	test_click(TEST_SAVE_X, TEST_BUTTON_Y);
	test_expect("other-saved-words", !test_view.editing);
	test_reopen();
	item = test_item(0);
	expected[0] = 'a';
	memcpy(expected + 1, details, strlen(details) + 1U);
	test_expect("other-whole", item != NULL && item->text != NULL && strcmp(item->text, expected) == 0);
	test_expect("other-still-one", test_count() == 1U);
	(void)test_read(path, after, sizeof(after));
	test_expect("other-folds", test_folds_whole(after));
	test_expect("other-alarm-again", strstr(after, "UID:alarm-uid\r\n") != NULL && strstr(after, "DESCRIPTION:Reminder\r\n") != NULL);

	/* Words longer than are read: the end is not shown, so a change of them is not kept and the file is as it was. */
	test_clear_store();
	length = (size_t)snprintf(file, sizeof(file), "BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:full\r\nDTSTART;VALUE=DATE:20261230\r\nSUMMARY:Full\r\nDESCRIPTION:");
	for (i = 0; i < 70000U; i++) {
		file[length++] = 'x';
		if (i % 70U == 69U) {
			memcpy(file + length, "\r\n ", 3U);
			length += 3U;
		}
	}
	length += (size_t)snprintf(file + length, sizeof(file) - length, "\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
	(void)snprintf(path, sizeof(path), "%s/Work/full.ics", test_folder);
	test_write(path, file, length);
	test_reopen();
	test_open_day(2026, 12, 30);
	for (i = 0; i < 8100U; i++)
		test_view.edit_text.text[i] = ';';
	test_view.edit_text.text[i] = '\0';
	test_view.edit_text.length = i;
	test_view.edit_text.caret = i;
	test_view.edit_text.anchor = i;
	test_view.edit_text_changed = 1;
	test_log_clear();
	test_click(TEST_SAVE_X, TEST_BUTTON_Y);
	test_expect("full-refused", test_view.editing && strcmp(test_view.notice, "The details are too long to keep.") == 0);
	(void)test_read(path, after, sizeof(after));
	test_expect("full-file", strcmp(after, file) == 0);
	item = test_item(0);
	test_expect("full-kept", item != NULL && item->text != NULL && strlen(item->text) == 65536U);
}

/*
 * With its folder not writable: a dropped event opens unsaved and the next
 * text is not taken; a change of a kept event is not saved, and its file,
 * title and details stay as they were.
 */
static void
test_failures_kept(void)
{
	static char before[4096];
	static char after[4096];
	const struct cal_item *item;
	char folder[1024];
	char path[1024];
	int status;
	int taken;

	test_clear_store();
	(void)snprintf(folder, sizeof(folder), "%s/Work", test_folder);
	status = chmod(folder, 0500);
	test_expect("fail-mode", status == 0);
	taken = test_drop_cell("kept nowhere", test_cell(2026, 12, 30));
	test_expect("fail-taken", taken == 1 && test_count() == 0U);
	test_expect("fail-editor", test_view.editing && test_view.edit_index == -1 && test_view.edit_changed);
	test_expect("fail-words", strcmp(test_view.edit_text.text, "kept nowhere") == 0);
	test_expect("fail-notice", strcmp(test_view.notice, "The event could not be kept.") == 0);
	taken = test_drop_cell("another", test_cell(2026, 12, 31));
	test_expect("fail-second", taken == 0 && strcmp(test_view.edit_title.text, "kept nowhere") == 0);
	(void)chmod(folder, 0700);

	/* A kept event, then changed while the folder is not writable. */
	test_clear_store();
	taken = test_drop_cell("kept\nsecond line", test_cell(2026, 12, 30));
	item = test_item(0);
	if (taken != 1 || item == NULL) {
		test_expect("fail-kept-made", 0);
		return;
	}
	test_item_path(item, path, sizeof(path));
	(void)test_read(path, before, sizeof(before));
	status = chmod(folder, 0500);
	test_expect("fail-mode-again", status == 0);
	kl_field_set(&test_view.edit_title, "changed");
	kl_text_area_set(&test_view.edit_text, "changed words");
	test_view.edit_text_changed = 1;
	test_click(TEST_SAVE_X, TEST_BUTTON_Y);
	test_expect("fail-open", test_view.editing && strcmp(test_view.notice, "The event could not be kept.") == 0);
	(void)test_read(path, after, sizeof(after));
	test_expect("fail-file", strcmp(before, after) == 0);
	item = test_item(0);
	test_expect("fail-memory", item != NULL && strcmp(item->title, "kept") == 0 && item->text != NULL && strcmp(item->text, "kept\nsecond line") == 0);
	(void)chmod(folder, 0700);
}

/*
 * A text of blanks makes nothing; a long one is cut with a word of it; bytes
 * that are not UTF-8 are kept as '?'; a text that could not be read makes
 * nothing; all calendars hidden, Work is shown again.
 */
static void
test_odd_texts(void)
{
	static char words[9001];
	const struct cal_item *item;
	size_t i;
	int taken;

	test_clear_store();
	taken = test_drop_cell(" \n\t \n", test_cell(2026, 12, 30));
	test_expect("blank", taken == 0 && test_count() == 0U && !test_view.editing);
	test_expect("blank-notice", strcmp(test_view.notice, "There is no text to add.") == 0);

	for (i = 0; i < 9000U; i++)
		words[i] = 'w';
	memcpy(words, "1/8 ", 4U);
	words[9000] = '\0';
	test_log_clear();
	taken = test_drop_outside(words);
	item = test_item(0);
	test_expect("cut", taken == 1 && item != NULL && item->text != NULL && strlen(item->text) == 8191U);
	test_expect("cut-notice", strcmp(test_view.notice, "The text was too long; its start was kept.") == 0);
	test_expect("cut-log", test_log_has("cut=1\n"));

	test_clear_store();
	taken = test_drop_cell("lunch \xff\xfe end", test_cell(2026, 12, 30));
	item = test_item(0);
	test_expect("broken", taken == 1 && item != NULL && item->text != NULL && strcmp(item->text, "lunch ?? end") == 0);

	test_clear_store();
	(void)cal_view_text_over(&test_view, 40.0, 300.0);
	cal_view_text_failed(&test_view, test_now);
	test_expect("unread", test_view.text_over == 0 && test_count() == 0U && strcmp(test_view.notice, "The text could not be read.") == 0);

	test_clear_store();
	test_view.hidden = (1U << CAL_LISTS) - 1U;
	test_settle();
	test_log_clear();
	taken = test_drop_cell("hidden", test_cell(2026, 12, 30));
	test_expect("shown", taken == 1 && (test_view.hidden & (1U << CAL_WORK)) == 0U && test_log_has("LIST Work shown=1\n"));
	test_view.hidden = 0U;
}

/* A date that is no day is not saved, and the date field takes the keyboard. */
static void
test_bad_dates(void)
{
	static const char *const dates[] = { "2026-02-30", "", "12/29", "1899-12-31", "3000-01-01", "2027-1-05" };
	size_t i;
	int taken;

	test_clear_store();
	taken = test_drop_outside("no day here");
	test_expect("bad-open", taken == 1 && test_view.editing);
	for (i = 0; i < sizeof(dates) / sizeof(dates[0]); i++) {
		kl_field_set(&test_view.edit_date, dates[i]);
		kl_ui_clear_focus(test_ui);
		test_view.notice[0] = '\0';
		test_click(TEST_SAVE_X, TEST_BUTTON_Y);
		test_frame();
		test_expect("bad-kept", test_view.editing && test_count() == 0U);
		test_expect("bad-notice", strcmp(test_view.notice, "Write the date as 2026-12-31.") == 0);
		test_expect("bad-focus", kl_ui_has_focus(test_ui, TEST_ID_DATE, 0U));
	}
	kl_field_set(&test_view.edit_date, "2028-02-29");
	test_click(TEST_SAVE_X, TEST_BUTTON_Y);
	test_expect("leap", !test_view.editing && test_count() == 1U && test_day_is(&test_item(0)->date, 2028, 2, 29));
}

/*
 * An event another program dated before the years the editor takes is saved
 * with another title while its date field is left as it was; a date written
 * over it is still held to the years.
 */
static void
test_old_day(void)
{
	static const char text[] = "BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:old\r\nDTSTART;VALUE=DATE:18500312\r\nSUMMARY:Old\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	static char after[4096];
	const struct cal_item *item;
	char path[1024];

	test_clear_store();
	(void)snprintf(path, sizeof(path), "%s/Work/old.ics", test_folder);
	test_write(path, text, strlen(text));
	test_reopen();
	test_open_day(1850, 3, 12);
	test_expect("old-date", strcmp(test_view.edit_date.text, "1850-03-12") == 0);

	/* Another day outside the years is refused. */
	kl_field_set(&test_view.edit_date, "1850-03-13");
	test_click(TEST_SAVE_X, TEST_BUTTON_Y);
	test_frame();
	test_expect("old-moved-refused", test_view.editing && strcmp(test_view.notice, "Write the date as 2026-12-31.") == 0);

	/* The date as it was, the title changed: saved, the day kept. */
	kl_field_set(&test_view.edit_date, "1850-03-12");
	kl_field_set(&test_view.edit_title, "Older");
	kl_ui_clear_focus(test_ui);
	test_click(TEST_SAVE_X, TEST_BUTTON_Y);
	test_expect("old-saved", !test_view.editing);
	(void)test_read(path, after, sizeof(after));
	test_expect("old-title", strstr(after, "SUMMARY:Older\r\n") != NULL);
	test_expect("old-start", strstr(after, "DTSTART;VALUE=DATE:18500312\r\n") != NULL);
	item = test_item(0);
	test_expect("old-item", test_count() == 1U && item != NULL && test_day_is(&item->date, 1850, 3, 12));
	test_clear_store();
}

/*
 * In a window too narrow for the panel the editor covers the months; a text
 * dropped on the part under it goes to the day the text names, not to the
 * hidden cell's.
 */
static void
test_narrow(void)
{
	const struct cal_cell *cell;
	const struct cal_item *item;
	struct kl_rect card;
	size_t i;
	double x;
	double y;
	int taken;

	test_clear_store();
	test_width = TEST_NARROW_WIDTH;
	test_style.canvas = &test_small;
	test_settle();
	taken = test_drop_cell("first", test_cell(2026, 12, 9));
	test_expect("narrow-first", taken == 1 && test_view.editing);
	card = test_view.edit_card;
	test_expect("narrow-card", card.width > 0);
	cell = NULL;
	for (i = 0; i < test_view.cell_count; i++) {
		x = (double)test_view.cells[i].rect.x + (double)test_view.cells[i].rect.width / 2.0;
		y = (double)test_view.cells[i].rect.y + (double)test_view.cells[i].rect.height / 2.0;
		if (x >= card.x && x < card.x + card.width && y >= card.y && y < card.y + card.height) {
			cell = &test_view.cells[i];
			break;
		}
	}
	if (cell == NULL) {
		test_expect("narrow-under", 0);
	} else {
		x = (double)cell->rect.x + (double)cell->rect.width / 2.0;
		y = (double)cell->rect.y + (double)cell->rect.height / 2.0;
		taken = test_drop_at("2027-04-05 under the card", strlen("2027-04-05 under the card"), x, y);
		item = test_item(1);
		test_expect("narrow-hidden-cell", taken == 1 && item != NULL && test_day_is(&item->date, 2027, 4, 5));
	}

	/* The card goes with the editor. */
	test_view.editing = 0;
	test_settle();
	test_expect("narrow-no-card", test_view.edit_card.width == 0);
	test_width = TEST_WIDTH;
	test_style.canvas = &test_canvas;
}
