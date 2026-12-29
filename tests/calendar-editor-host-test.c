/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drives Calendar's editor (userland/desktop/calendar/editor.c) on the host
 * as the window would, with the widgets found by their ids, and checks the
 * files it writes: every field, the repeats and their ends, one, later and
 * all turns changed and deleted, rules and lines it does not know, a time
 * zone across a clock change, the errors and the keys, narrow windows, and a
 * write that fails when a series is parted.  libkeiland's ui.c is included
 * so that the test finds a widget's place.
 *
 *     calendar-editor-host-test FONT FALLBACK PREFIX FOLDER
 *
 * The system's zone is Asia/Tokyo and today is 2026-10-05.  With DARK set in
 * the environment the pictures are in the dark appearance.  Writes
 * PREFIX-NAME.ppm pictures; prints "PASS name" or "FAIL name" for each
 * check and exits with 1 when one failed.
 */

#include "userland/desktop/libkeiland/ui/ui.c"

#include "userland/desktop/calendar/calendar.h"
#include "userland/desktop/calendar/editor.h"
#include "userland/desktop/calendar/model.h"

#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* The window's largest size. */
#define TEST_WIDTH	1280
#define TEST_HEIGHT	800

/* The key codes of Tab and Esc. */
#define TEST_KEY_TAB	15U

/* The frame's pixels, size and time. */
static uint32_t test_pixels[TEST_WIDTH * TEST_HEIGHT];
static int test_width = TEST_WIDTH;
static int test_height = TEST_HEIGHT;
static uint64_t test_now = 1000000000U;

/* The view, its widgets and style. */
static struct cal_view test_view;
static struct kl_ui *test_ui;
static struct kl_style test_style;
static struct kl_canvas test_canvas;
static struct kl_text test_text;

/* The folder of the stores, the pictures' prefix and the stores made. */
static const char *test_folder;
static const char *test_prefix;
static char test_root[1024];
static unsigned test_roots;

/* The checks that failed. */
static int test_failures;

int main(int argc, char **argv);
static void test_expect(const char *name, int good);
static void test_frame(void);
static void test_new_store(const char *label);
static int test_find(uint32_t id, struct kl_rect *rect);
static void test_press(uint32_t id);
static void test_key(uint32_t key, unsigned modifiers);
static void test_put(const char *folder, const char *name, const char *body);
static const char *test_read(const char *folder, unsigned *files);
static void test_open_turn(int year, int month, int day);
static const char *test_turns(void);
static void test_picture(const char *name);
static void test_case_fields(void);
static void test_case_repeats(void);
static void test_case_reaches(void);
static void test_case_unknown(void);
static void test_case_zone(void);
static void test_case_errors(void);
static void test_case_narrow(void);
static void test_case_parted(void);

/*
 * Runs the cases.
 */
int
main(
	int argc,
	char **argv)
{
	struct cal_date today;
	int error;

	if (argc != 5) {
		fprintf(stderr, "usage: calendar-editor-host-test FONT FALLBACK PREFIX FOLDER\n");
		return 2;
	}
	setenv("TZ", "Asia/Tokyo", 1);
	(void)ce_zone_system_again();
	test_prefix = argv[3];
	test_folder = argv[4];
	(void)mkdir(test_folder, 0700);
	error = kl_text_open(&test_text, argv[1], argv[2]);
	if (error != 0)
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

	/* The view over an empty store. */
	test_new_store("first");
	today.year = 2026;
	today.month = 10;
	today.day = 5;
	error = cal_view_init(&test_view, &today, test_now);
	if (error != 0)
		return 2;
	test_view.reduce_motion = 1;
	test_frame();

	/* The cases. */
	test_case_fields();
	test_case_repeats();
	test_case_reaches();
	test_case_unknown();
	test_case_zone();
	test_case_errors();
	test_case_narrow();
	test_case_parted();

	printf("calendar-editor-host-test: %s\n", test_failures == 0 ? "PASS" : "FAIL");
	return test_failures == 0 ? 0 : 1;
}

/* Says whether a check holds. */
static void
test_expect(
	const char *name,
	int good)
{
	if (good) {
		printf("PASS %s\n", name);
		return;
	}
	printf("FAIL %s (notice \"%s\")\n", name, test_view.notice);
	test_failures++;
}

/* Draws a frame (again while the view asks) and gives the view the keys no widget took. */
static void
test_frame(
	void)
{
	struct kl_event event;
	int turns;
	int taken;

	for (turns = 0; turns < 4; turns++) {
		test_view.again = 0;
		test_now += 20000U;
		kl_ui_begin(test_ui, test_now);
		cal_view_draw(&test_view, test_ui, &test_style, test_width, test_height, test_now);
		(void)kl_ui_end(test_ui, test_now);
		for (;;) {
			taken = kl_ui_take(test_ui, &event);
			if (!taken)
				break;
			if (event.kind == KL_EVENT_KEY) {
				cal_view_key(&test_view, event.code, event.modifiers, test_now);
				test_view.again = 1;
			}
		}
		if (!test_view.again)
			break;
	}
}

/* Opens a new empty store under the folder. */
static void
test_new_store(
	const char *label)
{
	int error;

	test_roots++;
	(void)snprintf(test_root, sizeof(test_root), "%s/%u-%s", test_folder, test_roots, label);
	error = cal_store_open(test_root);
	if (error != 0) {
		fprintf(stderr, "store %s error=%d\n", test_root, error);
		exit(2);
	}
	(void)cal_model_changed();
}

/* The place of a widget of the frame shown; 0 when not drawn. */
static int
test_find(
	uint32_t id,
	struct kl_rect *rect)
{
	size_t i;

	for (i = 0; i < test_ui->shown_count; i++) {
		if (test_ui->shown[i].kind == UI_KIND_HIT && test_ui->shown[i].id == id) {
			*rect = test_ui->shown[i].rect;
			return 1;
		}
	}
	return 0;
}

/* Clicks a widget and draws. */
static void
test_press(
	uint32_t id)
{
	struct kl_rect rect;
	int found;

	found = test_find(id, &rect);
	if (!found) {
		printf("FAIL widget %u not drawn\n", id);
		test_failures++;
		return;
	}
	test_now += 1000000U;
	(void)kl_ui_pointer_motion(test_ui, (double)(rect.x + rect.width / 2), (double)(rect.y + rect.height / 2));
	(void)kl_ui_pointer_button(test_ui, 1, test_now);
	(void)kl_ui_pointer_button(test_ui, 0, test_now + 50000U);
	test_frame();
}

/* Presses a key and draws. */
static void
test_key(
	uint32_t key,
	unsigned modifiers)
{
	test_now += 100000U;
	(void)kl_ui_key(test_ui, key, 1, modifiers);
	test_frame();
}

/* Writes a file of one event into a calendar's folder. */
static void
test_put(
	const char *folder,
	const char *name,
	const char *body)
{
	char path[1200];
	FILE *file;

	(void)snprintf(path, sizeof(path), "%s/%s/%s.ics", test_root, folder, name);
	file = fopen(path, "wb");
	if (file == NULL)
		exit(2);
	fprintf(file, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Test//EN\r\nBEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20260101T000000Z\r\n%sEND:VEVENT\r\nEND:VCALENDAR\r\n", name, body);
	(void)fclose(file);
	(void)cal_store_open(test_root);
	(void)cal_model_changed();
}

/* Every file of a calendar's folder, one after another; *files how many. */
static const char *
test_read(
	const char *folder,
	unsigned *files)
{
	static char all[65536];
	char path[1400];
	struct dirent *entry;
	size_t length;
	DIR *dir;
	FILE *file;

	length = 0U;
	*files = 0U;
	(void)snprintf(path, sizeof(path), "%s/%s", test_root, folder);
	dir = opendir(path);
	if (dir == NULL)
		return "";
	for (entry = readdir(dir); entry != NULL; entry = readdir(dir)) {
		if (strstr(entry->d_name, ".ics") == NULL)
			continue;
		(void)snprintf(path, sizeof(path), "%s/%s/%s", test_root, folder, entry->d_name);
		file = fopen(path, "rb");
		if (file == NULL)
			continue;
		length += fread(all + length, 1U, sizeof(all) - 1U - length, file);
		(void)fclose(file);
		(*files)++;
	}
	(void)closedir(dir);
	all[length] = '\0';
	return all;
}

/* Opens the editor on the first turn of a day, as a click on it would. */
static void
test_open_turn(
	int year,
	int month,
	int day)
{
	const struct cal_picture *picture;
	struct cal_turn turns[8];
	struct view_entry entry;
	struct cal_date date;
	size_t count;

	date.year = year;
	date.month = month;
	date.day = day;
	cal_model_range(&date, &date);
	picture = cal_model_take();
	count = cal_picture_day(picture, &date, turns, 8U, NULL);
	if (count == 0U) {
		printf("FAIL no turn on %d-%d-%d\n", year, month, day);
		test_failures++;
		return;
	}
	memset(&entry, 0, sizeof(entry));
	entry.index = turns[0].item;
	entry.marks = turns[0].marks;
	entry.first = turns[0].first;
	entry.last = turns[0].last;
	(void)snprintf(entry.name, sizeof(entry.name), "%s", turns[0].name);
	editor_open(&test_view, entry.index, &entry, test_now);
	test_frame();
}

/* The turns of the Thursdays of October 2026, as "day:title@minute ". */
static const char *
test_turns(
	void)
{
	static char line[512];
	const struct cal_picture *picture;
	struct cal_turn turns[8];
	struct cal_date date;
	size_t length;
	size_t count;
	size_t i;
	int day;

	length = 0U;
	line[0] = '\0';
	for (day = 1; day <= 29; day += 7) {
		date.year = 2026;
		date.month = 10;
		date.day = day;
		cal_model_range(&date, &date);
		picture = cal_model_take();
		count = cal_picture_day(picture, &date, turns, 8U, NULL);
		for (i = 0; i < count; i++)
			length += (size_t)snprintf(line + length, sizeof(line) - length, "%d:%s@%d ", day, turns[i].title, turns[i].start);
	}
	return line;
}

/* Writes the frame as PREFIX-NAME.ppm. */
static void
test_picture(
	const char *name)
{
	char path[1024];
	FILE *file;
	uint32_t pixel;
	int x;
	int y;

	(void)snprintf(path, sizeof(path), "%s-%s.ppm", test_prefix, name);
	file = fopen(path, "wb");
	if (file == NULL)
		return;
	fprintf(file, "P6\n%d %d\n255\n", test_width, test_height);
	for (y = 0; y < test_height; y++) {
		for (x = 0; x < test_width; x++) {
			pixel = test_pixels[y * TEST_WIDTH + x];
			(void)fputc((int)((pixel >> 16) & 0xffU), file);
			(void)fputc((int)((pixel >> 8) & 0xffU), file);
			(void)fputc((int)(pixel & 0xffU), file);
		}
	}
	(void)fclose(file);
}

/* Case 1: every field filled and saved into a new file. */
static void
test_case_fields(
	void)
{
	struct cal_date date;
	const struct ce_group *group;
	const char *files;
	unsigned count;
	size_t items;

	test_new_store("fields");
	date.year = 2026;
	date.month = 10;
	date.day = 8;
	editor_new(&test_view, CAL_WORK, &date);
	test_frame();
	test_picture("new");
	kl_field_set(&test_view.edit_title, "Review");
	kl_field_set(&test_view.edit_start, "09:30");
	test_frame();
	test_expect("end-follows", strcmp(test_view.edit_end.text, "10:30") == 0);
	kl_field_set(&test_view.edit_end, "10:45");
	kl_field_set(&test_view.edit_place, "Room 4");
	kl_text_area_set(&test_view.edit_text, "Agenda");
	test_view.edit_text_changed = 1;

	/* One hour before. */
	test_press(CAL_ID_EDIT_ALERT);
	test_picture("alert");
	test_press(CAL_ID_EDIT_OPTION + 5U);

	/* Every week, three times. */
	test_press(CAL_ID_EDIT_REPEAT);
	test_press(CAL_ID_EDIT_OPTION + CAL_REPEAT_WEEKLY);
	test_press(CAL_ID_EDIT_ENDS + CAL_ENDS_COUNT);
	kl_field_set(&test_view.edit_times, "3");
	test_frame();
	test_picture("repeat");
	test_press(CAL_ID_EDIT_BACK);
	test_press(CAL_ID_EDIT_SAVE);

	/* The file. */
	files = test_read("Work", &count);
	test_expect("fields-one-file", count == 1U && !test_view.editing);
	test_expect("fields-start", strstr(files, "DTSTART:20261008T093000\r\n") != NULL);
	test_expect("fields-end", strstr(files, "DTEND:20261008T104500\r\n") != NULL);
	test_expect("fields-place", strstr(files, "LOCATION:Room 4\r\n") != NULL);
	test_expect("fields-notes", strstr(files, "DESCRIPTION:Agenda\r\n") != NULL);
	test_expect("fields-rule", strstr(files, "RRULE:") != NULL && strstr(files, "FREQ=WEEKLY") != NULL && strstr(files, "BYDAY=TH") != NULL && strstr(files, "COUNT=3") != NULL);
	test_expect("fields-alarm", strstr(files, "BEGIN:VALARM\r\n") != NULL);
	(void)cal_items(&items);
	group = cal_store_group(0);
	test_expect("fields-alarm-read", items == 1U && group != NULL && group->master->alarm_count == 1U && group->master->alarms[0] == 60);
	test_expect("fields-turns", strcmp(test_turns(), "8:Review@570 15:Review@570 22:Review@570 ") == 0);
}

/* Case 2: every kind of repeat with every end, from Thursday 2026-10-08. */
static void
test_case_repeats(
	void)
{
	static const char *const freqs[6] = { "", "FREQ=DAILY", "FREQ=WEEKLY", "FREQ=MONTHLY", "FREQ=MONTHLY", "FREQ=YEARLY" };
	struct cal_date date;
	const char *files;
	const char *rule;
	char name[64];
	char line[256];
	unsigned count;
	size_t length;
	int good;
	int kind;
	int ends;

	for (kind = CAL_REPEAT_NEVER; kind <= CAL_REPEAT_YEARLY; kind++) {
		for (ends = CAL_ENDS_NEVER; ends <= CAL_ENDS_COUNT; ends++) {
			if (kind == CAL_REPEAT_NEVER && ends != CAL_ENDS_NEVER)
				continue;
			(void)snprintf(name, sizeof(name), "kind%d-end%d", kind, ends);
			test_new_store(name);
			date.year = 2026;
			date.month = 10;
			date.day = 8;
			editor_new(&test_view, CAL_WORK, &date);
			test_frame();
			test_press(CAL_ID_EDIT_REPEAT);
			test_press(CAL_ID_EDIT_OPTION + (uint32_t)kind);
			if (kind != CAL_REPEAT_NEVER) {
				test_press(CAL_ID_EDIT_ENDS + (uint32_t)ends);
				if (ends == CAL_ENDS_DATE)
					kl_field_set(&test_view.edit_until, "2026-12-31");
				if (ends == CAL_ENDS_COUNT)
					kl_field_set(&test_view.edit_times, "5");
				test_press(CAL_ID_EDIT_BACK);
			}
			test_press(CAL_ID_EDIT_SAVE);
			files = test_read("Work", &count);
			rule = strstr(files, "RRULE:");
			line[0] = '\0';
			if (rule != NULL) {
				length = strcspn(rule, "\r");
				if (length >= sizeof(line))
					length = sizeof(line) - 1U;
				memcpy(line, rule, length);
				line[length] = '\0';
			}
			good = count == 1U && !test_view.editing;
			if (kind == CAL_REPEAT_NEVER)
				good = good && rule == NULL;
			else
				good = good && strstr(line, freqs[kind]) != NULL;
			if (kind == CAL_REPEAT_WEEKLY)
				good = good && strstr(line, "BYDAY=TH") != NULL;
			if (kind == CAL_REPEAT_MONTHLY_WEEKDAY)
				good = good && strstr(line, "BYDAY=2TH") != NULL;
			if (kind == CAL_REPEAT_DAILY || kind == CAL_REPEAT_MONTHLY_DAY || kind == CAL_REPEAT_YEARLY)
				good = good && strstr(line, "BYDAY") == NULL && strstr(line, "BYMONTH") == NULL;
			if (kind != CAL_REPEAT_NEVER && ends == CAL_ENDS_NEVER)
				good = good && strstr(line, "COUNT") == NULL && strstr(line, "UNTIL") == NULL;
			if (ends == CAL_ENDS_COUNT)
				good = good && strstr(line, "COUNT=5") != NULL;
			if (ends == CAL_ENDS_DATE)
				good = good && strstr(line, "UNTIL=20261231T235959") != NULL;
			test_expect(name, good);
			if (!good)
				printf("  rule %s\n", line);
		}
	}
}

/* Case 3: one, this and later, and all turns changed and deleted, from the second of four Thursdays. */
static void
test_case_reaches(
	void)
{
	static const char *const series = "SUMMARY:Sync\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\n";
	static const char *const changed[3] = {
		"8:Sync@600 15:Changed@660 22:Sync@600 29:Sync@600 ",
		"8:Sync@600 15:Changed@660 22:Changed@660 29:Changed@660 ",
		"8:Changed@660 15:Changed@660 22:Changed@660 29:Changed@660 "
	};
	static const char *const deleted[3] = { "8:Sync@600 22:Sync@600 29:Sync@600 ", "8:Sync@600 ", "" };
	static const unsigned files_after[3] = { 1U, 2U, 1U };
	static const uint32_t ids[3] = { CAL_ID_EDIT_ONE, CAL_ID_EDIT_LATER, CAL_ID_EDIT_DELETE_ALL };
	const char *turns;
	char name[32];
	unsigned count;
	int reach;

	for (reach = 0; reach < 3; reach++) {
		(void)snprintf(name, sizeof(name), "change%d", reach);
		test_new_store(name);
		test_put("Work", "s", series);
		test_open_turn(2026, 10, 15);
		kl_field_set(&test_view.edit_title, "Changed");
		kl_field_set(&test_view.edit_start, "11:00");
		test_frame();
		test_press(CAL_ID_EDIT_SAVE);
		test_expect("reach-asks", test_view.editing && test_view.edit_confirm == CAL_ASK_SAVE);
		if (reach == 1)
			test_picture("ask");
		test_press(ids[reach]);
		turns = test_turns();
		test_expect(name, !test_view.editing && strcmp(turns, changed[reach]) == 0);
		if (strcmp(turns, changed[reach]) != 0)
			printf("  got %s\n", turns);
		(void)test_read("Work", &count);
		test_expect("change-files", count == files_after[reach]);

		(void)snprintf(name, sizeof(name), "delete%d", reach);
		test_new_store(name);
		test_put("Work", "s", series);
		test_open_turn(2026, 10, 15);
		test_press(CAL_ID_EDIT_DELETE);
		test_expect("delete-asks", test_view.edit_confirm == CAL_ASK_DELETE);
		test_press(ids[reach]);
		turns = test_turns();
		test_expect(name, !test_view.editing && strcmp(turns, deleted[reach]) == 0);
		if (strcmp(turns, deleted[reach]) != 0)
			printf("  got %s\n", turns);
	}

	/* The first turn has no "this and later"; a new repeat no "this event". */
	test_new_store("first-turn");
	test_put("Work", "s", series);
	test_open_turn(2026, 10, 8);
	test_press(CAL_ID_EDIT_DELETE);
	test_expect("first-no-later", test_view.edit_offer == ((1U << CE_REACH_ONE) | (1U << CE_REACH_ALL)));
	test_press(CAL_ID_EDIT_KEEP);
	test_expect("ask-cancel", test_view.editing && test_view.edit_confirm == CAL_ASK_NONE);
	test_press(CAL_ID_EDIT_REPEAT);
	test_press(CAL_ID_EDIT_OPTION + CAL_REPEAT_DAILY);
	test_press(CAL_ID_EDIT_BACK);
	test_press(CAL_ID_EDIT_SAVE);
	test_expect("rule-no-one", test_view.edit_offer == (1U << CE_REACH_ALL));

	/* A changed turn a new repeat would lose is told first. */
	test_new_store("lost");
	test_put("Work", "s", "SUMMARY:Sync\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\nEXDATE:20261022T100000\r\n");
	test_open_turn(2026, 10, 8);
	test_press(CAL_ID_EDIT_REPEAT);
	test_press(CAL_ID_EDIT_OPTION + CAL_REPEAT_MONTHLY_DAY);
	test_press(CAL_ID_EDIT_BACK);
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	test_expect("lost-told", test_view.edit_confirm == CAL_ASK_LOST && test_view.edit_lost_gone == 1U && test_view.edit_lost_changed == 0U);
	test_picture("lost");
	test_press(CAL_ID_EDIT_CONTINUE);
	test_expect("lost-continued", !test_view.editing && strstr(test_read("Work", &count), "FREQ=MONTHLY") != NULL);
}

/* Case 4: a rule, alerts and lines the editor does not know stay when the title is changed. */
static void
test_case_unknown(
	void)
{
	static const char *const lines[] = {
		"DTSTART:20261029T090000\r\n", "DTEND:20261029T100000\r\n", "RRULE:FREQ=MONTHLY;BYDAY=TH;BYSETPOS=-1\r\n",
		"X-FOO;X-BAR=1:keep me\r\n", "CATEGORIES:Work\r\n", "TRIGGER:-PT15M\r\n", "TRIGGER:-P1D\r\n"
	};
	const char *files;
	unsigned count;
	size_t i;
	int good;

	test_new_store("unknown");
	test_put("Work", "u",
		"DTSTART:20261029T090000\r\nDTEND:20261029T100000\r\nRRULE:FREQ=MONTHLY;BYDAY=TH;BYSETPOS=-1\r\nSUMMARY:Board\r\n"
		"X-FOO;X-BAR=1:keep me\r\nCATEGORIES:Work\r\n"
		"BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT15M\r\nDESCRIPTION:a\r\nEND:VALARM\r\n"
		"BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-P1D\r\nDESCRIPTION:b\r\nEND:VALARM\r\n");
	test_open_turn(2026, 10, 29);
	test_picture("unknown");
	test_press(CAL_ID_EDIT_ALERT);
	test_expect("unknown-alert-kept", test_view.edit_alarm == CAL_ALARM_KEEP);
	test_press(CAL_ID_EDIT_BACK);
	test_expect("unknown-rule-kept", test_view.edit_repeat.kind == CAL_REPEAT_KEEP && strcmp(test_view.edit_words, "A special monthly repeat") == 0);
	kl_field_set(&test_view.edit_title, "Council");
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	files = test_read("Work", &count);
	good = count == 1U && strstr(files, "SUMMARY:Council\r\n") != NULL;
	for (i = 0; i < sizeof(lines) / sizeof(lines[0]); i++)
		good = good && strstr(files, lines[i]) != NULL;
	test_expect("unknown-bytes-kept", good);
}

/* Case 5: an event in New York moved a day, across the start of its summer time. */
static void
test_case_zone(
	void)
{
	const char *files;
	unsigned count;

	test_new_store("zone");
	test_put("Work", "z", "SUMMARY:Call\r\nDTSTART;TZID=America/New_York:20270313T090000\r\nDTEND;TZID=America/New_York:20270313T100000\r\n");
	test_open_turn(2027, 3, 13);
	test_expect("zone-shown", strcmp(test_view.edit_date.text, "2027-03-13") == 0 && strcmp(test_view.edit_start.text, "23:00") == 0 &&
		strcmp(test_view.edit_end_date.text, "2027-03-14") == 0 && strcmp(test_view.edit_end.text, "00:00") == 0);
	test_picture("zone");
	kl_field_set(&test_view.edit_date, "2027-03-14");
	test_frame();
	test_expect("zone-follows", strcmp(test_view.edit_end_date.text, "2027-03-15") == 0);
	test_press(CAL_ID_EDIT_SAVE);
	files = test_read("Work", &count);
	test_expect("zone-written", strstr(files, "DTSTART;TZID=America/New_York:20270314T100000\r\n") != NULL && strstr(files, "DTEND;TZID=America/New_York:20270314T110000\r\n") != NULL);
}

/* Case 6: the errors and their focus, Esc and the way back, and the order Tab takes. */
static void
test_case_errors(
	void)
{
	static const uint32_t order[] = {
		CAL_ID_EDIT_ALL_DAY, CAL_ID_EDIT_DATE, CAL_ID_EDIT_START, CAL_ID_EDIT_END_DATE, CAL_ID_EDIT_END,
		CAL_ID_EDIT_CALENDAR, CAL_ID_EDIT_REPEAT, CAL_ID_EDIT_ALERT, CAL_ID_EDIT_PLACE, CAL_ID_EDIT_TEXT,
		CAL_ID_EDIT_DELETE, CAL_ID_EDIT_CANCEL, CAL_ID_EDIT_SAVE
	};
	char name[32];
	size_t i;

	test_new_store("errors");
	test_put("Work", "e", "SUMMARY:One\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\n");
	test_open_turn(2026, 10, 8);
	kl_field_set(&test_view.edit_end, "09:00");
	test_press(CAL_ID_EDIT_SAVE);
	test_expect("end-before", test_view.editing && strcmp(test_view.notice, "The end is before the start.") == 0 && kl_ui_has_focus(test_ui, CAL_ID_EDIT_END, 0U));
	kl_field_set(&test_view.edit_end, "11:00");
	kl_field_set(&test_view.edit_date, "2026-13-01");
	test_press(CAL_ID_EDIT_SAVE);
	test_expect("bad-date", strcmp(test_view.notice, "Write the date as 2026-12-31.") == 0 && kl_ui_has_focus(test_ui, CAL_ID_EDIT_DATE, 0U));
	kl_field_set(&test_view.edit_date, "2026-10-08");
	kl_field_set(&test_view.edit_start, "25:00");
	test_press(CAL_ID_EDIT_SAVE);
	test_expect("bad-time", strcmp(test_view.notice, "Write the times as 09:30.") == 0 && kl_ui_has_focus(test_ui, CAL_ID_EDIT_START, 0U));
	kl_field_set(&test_view.edit_start, "10:00");

	/* Esc on a page goes back, and so does the way back at its top. */
	test_press(CAL_ID_EDIT_REPEAT);
	test_key(KL_KEY_ESC, 0U);
	test_expect("esc-back", test_view.editing && test_view.edit_page == 0);
	test_press(CAL_ID_EDIT_CALENDAR);
	test_press(CAL_ID_EDIT_BACK);
	test_expect("way-back", test_view.editing && test_view.edit_page == 0);

	/* Tab from the title. */
	test_view.edit_focus = CAL_ID_EDIT_TITLE;
	test_frame();
	for (i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
		test_key(TEST_KEY_TAB, 0U);
		(void)snprintf(name, sizeof(name), "tab-%zu", i);
		test_expect(name, kl_ui_has_focus(test_ui, order[i], 0U));
	}
}

/* Narrow and short windows keep the buttons in the card and the window. */
static void
test_case_narrow(
	void)
{
	static const int sizes[3][2] = { { 900, 800 }, { 700, 800 }, { 900, 480 } };
	static const uint32_t ids[3] = { CAL_ID_EDIT_SAVE, CAL_ID_EDIT_CANCEL, CAL_ID_EDIT_DELETE };
	struct kl_rect rect;
	struct cal_date date;
	char name[32];
	int good;
	int i;
	int j;

	test_new_store("narrow");
	test_put("Work", "n", "SUMMARY:One\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\n");
	for (i = 0; i < 3; i++) {
		test_width = sizes[i][0];
		test_height = sizes[i][1];
		date.year = 2026;
		date.month = 10;
		date.day = 8;
		cal_view_select(&test_view, &date, test_now);
		test_open_turn(2026, 10, 8);
		(void)snprintf(name, sizeof(name), "narrow%d", i);
		test_picture(name);
		good = 1;
		for (j = 0; j < 3; j++) {
			if (!test_find(ids[j], &rect)) {
				good = 0;
				continue;
			}
			good = good && rect.x >= 0 && rect.x + rect.width <= test_width && rect.y >= 0 && rect.y + rect.height <= test_height;
		}
		test_expect(name, good);

		/* The pages and the question, in the narrowest window. */
		if (i == 1) {
			test_press(CAL_ID_EDIT_REPEAT);
			test_picture("narrow-repeat");
			test_press(CAL_ID_EDIT_BACK);
			test_press(CAL_ID_EDIT_ALERT);
			test_picture("narrow-alert");
			test_press(CAL_ID_EDIT_BACK);
			test_press(CAL_ID_EDIT_DELETE);
			test_picture("narrow-ask");
			test_press(CAL_ID_EDIT_KEEP);
		}
		test_press(CAL_ID_EDIT_CANCEL);
	}
	test_width = TEST_WIDTH;
	test_height = TEST_HEIGHT;
	test_frame();
}

/* Cases 7 and 8: a series parted keeps its lines in both files; others' series offer no later change; a failed write changes nothing. */
static void
test_case_parted(
	void)
{
	static const char *const series = "SUMMARY:Sync\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\n"
		"ATTACH:https://example.org/a.pdf\r\nCATEGORIES:Work\r\nX-ZED:1\r\n";
	const char *files;
	const char *second;
	char before[4096];
	char path[1200];
	unsigned count;
	FILE *file;

	test_new_store("parted");
	test_put("Work", "s", series);
	test_open_turn(2026, 10, 15);
	kl_field_set(&test_view.edit_title, "Changed");
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_LATER);
	files = test_read("Work", &count);
	second = strstr(files, "ATTACH:https://example.org/a.pdf\r\n");
	test_expect("parted-attach", count == 2U && second != NULL && strstr(second + 1, "ATTACH:https://example.org/a.pdf\r\n") != NULL);
	second = strstr(files, "X-ZED:1\r\n");
	test_expect("parted-x", second != NULL && strstr(second + 1, "X-ZED:1\r\n") != NULL);
	second = strstr(files, "CATEGORIES:Work\r\n");
	test_expect("parted-categories", second != NULL && strstr(second + 1, "CATEGORIES:Work\r\n") != NULL);

	/* Another's series: no later turns for a change, but for a delete. */
	test_new_store("invited");
	test_put("Work", "i", "SUMMARY:Theirs\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\n"
		"ORGANIZER:mailto:boss@example.org\r\nATTENDEE:mailto:me@example.org\r\n");
	test_open_turn(2026, 10, 15);
	kl_field_set(&test_view.edit_title, "Mine");
	test_press(CAL_ID_EDIT_SAVE);
	test_expect("invited-change", test_view.edit_offer == ((1U << CE_REACH_ONE) | (1U << CE_REACH_ALL)));
	test_press(CAL_ID_EDIT_KEEP);
	test_press(CAL_ID_EDIT_DELETE);
	test_expect("invited-delete", test_view.edit_offer == ((1U << CE_REACH_ONE) | (1U << CE_REACH_LATER) | (1U << CE_REACH_ALL)));

	/* The copy kept before a change cannot be made: the second write fails, and nothing changes. */
	test_new_store("failed");
	test_put("Work", "s", series);
	(void)snprintf(path, sizeof(path), "%s/.original", test_root);
	file = fopen(path, "wb");
	if (file != NULL)
		(void)fclose(file);
	files = test_read("Work", &count);
	(void)snprintf(before, sizeof(before), "%s", files);
	test_open_turn(2026, 10, 15);
	kl_field_set(&test_view.edit_title, "Changed");
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_LATER);
	files = test_read("Work", &count);
	test_expect("failed-unchanged", count == 1U && strcmp(files, before) == 0);
	test_expect("failed-told", test_view.editing && strcmp(test_view.notice, "The event could not be kept.") == 0);
	test_expect("failed-turns", strcmp(test_turns(), "8:Sync@600 15:Sync@600 22:Sync@600 29:Sync@600 ") == 0);
}

/*
 * Takes a log line of the view (printed, to follow a failure).
 */
void
cal_log(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	(void)printf("CALENDAR ");
	(void)vprintf(format, arguments);
	(void)printf("\n");
	va_end(arguments);
}

/* The appearance libkeiland's theme asks for: the light one, or the dark one with DARK set (the host test has no compositor to ask). */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	if (getenv("DARK") != NULL)
		return KL_APPEARANCE_DARK;

	return KL_APPEARANCE_LIGHT;
}
