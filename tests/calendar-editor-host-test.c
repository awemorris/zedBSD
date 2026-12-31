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
 * write that fails when a series is parted.  An account's events are opened
 * as the window hands them over, and what the editor asks of the feed is
 * checked, with the feed's answers given by the test.  What is asked before
 * others are told, and what does not carry over to a new repeat, is checked
 * from a table and on the question page.  The page of an event's copy is
 * opened, and what it asks of the feed, what it lists as lacking and the
 * folder it makes are checked.  libkeiland's ui.c is included so that the
 * test finds a widget's place.
 *
 *     calendar-editor-host-test FONT FALLBACK PREFIX FOLDER
 *
 * The system's zone is Asia/Tokyo and today is 2026-10-05.  With DARK set in
 * the environment the pictures are in the dark appearance.  Writes
 * PREFIX-NAME.ppm pictures; prints "PASS name" or "FAIL name" for each
 * check and exits with 1 when one failed.
 */

#include "userland/desktop/libkeiland/ui/ui.c"

#include "userland/desktop/calendar/ask.h"
#include "userland/desktop/calendar/calendar.h"
#include "userland/desktop/calendar/core/copy.h"
#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/ical.h"
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/calendar/editor.h"
#include "userland/desktop/calendar/labels.h"
#include "userland/desktop/calendar/model.h"
#include "userland/desktop/calendar/undo.h"
#include "userland/desktop/calendar/wish.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The window's largest size. */
#define TEST_WIDTH	1280
#define TEST_HEIGHT	800

/* The key codes of Tab, Esc and A. */
#define TEST_KEY_TAB	15U
#define TEST_KEY_A	30U

/* The series of an account with two later turns changed. */
#define TEST_ACCOUNT_CHANGED	TEST_ACCOUNT_SERIES "END:VEVENT\r\nBEGIN:VEVENT\r\nUID:acc1\r\nRECURRENCE-ID;TZID=Asia/Tokyo:20261015T100000\r\nDTSTART;TZID=Asia/Tokyo:20261015T130000\r\nDTEND;TZID=Asia/Tokyo:20261015T140000\r\nSUMMARY:Moved\r\nEND:VEVENT\r\nBEGIN:VEVENT\r\nUID:acc1\r\nRECURRENCE-ID;TZID=Asia/Tokyo:20261022T100000\r\nDTSTART;TZID=Asia/Tokyo:20261022T100000\r\nDTEND;TZID=Asia/Tokyo:20261022T110000\r\nSUMMARY:Renamed\r\n"

/* One meeting of an account, not repeating. */
#define TEST_ACCOUNT_ONCE	"DTSTART;TZID=Asia/Tokyo:20261008T100000\r\nDTEND;TZID=Asia/Tokyo:20261008T110000\r\nSUMMARY:Review\r\nLOCATION:Room\r\n"

/* The turn the guest of one turn is asked to. */
#define TEST_GUEST_TURN		"20261015T100000"

/* The meetings the table of questions is over. */
#define TEST_MEETING_HOST	0
#define TEST_MEETING_INVITED	1
#define TEST_MEETING_SHARED	2
#define TEST_MEETING_NONE	3
#define TEST_MEETING_GUEST	4
#define TEST_MEETINGS		5

/* What is done to a meeting in the table. */
#define TEST_DO_CHANGE		0
#define TEST_DO_ALARM		1
#define TEST_DO_REMOVE		2
#define TEST_DOINGS		3

/* The weekly event of an account, on Thursdays. */
#define TEST_ACCOUNT_SERIES	"DTSTART;TZID=Asia/Tokyo:20261001T100000\r\nDTEND;TZID=Asia/Tokyo:20261001T110000\r\nRRULE:FREQ=WEEKLY;BYDAY=TH\r\nSUMMARY:Standup\r\nLOCATION:Room\r\nDESCRIPTION:Daily notes\r\n"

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
static void test_put_raw(const char *folder, const char *name, const char *body);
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
static void test_case_account(void);
static void test_case_tell(void);
static void test_case_more(void);
static void test_case_copy(void);
static void test_copy_local(void);
static void test_copy_account(void);
static unsigned test_list(const char *name);
static int test_is_folder(const char *folder);
static struct cal_wish *test_copy_press(uint32_t id);
static struct ce_group *test_meeting(int meeting);
static void test_person(struct ce_event *event, const char *name, const char *mail, int self, int host);
static void test_account_open_case(void);
static void test_account_can(void);
static void test_account_errors(void);
static void test_account_new(void);
static void test_account_waiting(void);
static void test_account_asks(void);
static void test_account_lost(void);
static void test_account_body(void);
static void test_account_answer(void);
static void test_account_people(void);
static void test_case_buttons(void);
static void test_picture_in(const char *language, const char *name);
static struct ce_group *test_invitation(const char *body, unsigned others);
static struct ce_group *test_account_meeting(int meeting);
static struct ce_group *test_account_group(const char *body);
static void test_account_show(struct ce_group *group, int day, unsigned can, int can_write, int alarm_before);
static struct cal_wish *test_account_wish(void);
static struct cal_wish *test_held_wish(void);
static void test_case_undo(void);
static void test_account_calendars(void);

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
	test_case_account();
	test_case_tell();
	test_case_buttons();
	test_case_more();
	test_case_copy();
	test_case_undo();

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

/* Writes a calendar file as another program would, without reading it in. */
static void
test_put_raw(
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

/* Runs the cases of an account's events. */
static void
test_case_account(
	void)
{
	test_new_store("account");
	test_account_open_case();
	test_account_can();
	test_account_errors();
	test_account_new();
	test_account_waiting();
	test_account_asks();
	test_account_lost();
	test_account_body();
	test_account_answer();
	test_account_people();
}

/* An account's event opens with its fields, and a change or none becomes a wish or none. */
static void
test_account_open_case(
	void)
{
	struct ce_group *group;
	struct cal_wish *wish;
	const char *files;
	unsigned count;
	int same;

	group = test_account_group(TEST_ACCOUNT_SERIES);
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	test_picture("account-open");
	test_expect("account-title", strcmp(test_view.edit_title.text, "Standup") == 0);
	test_expect("account-place", strcmp(test_view.edit_place.text, "Room") == 0);
	test_expect("account-start", strcmp(test_view.edit_start.text, "10:00") == 0);
	test_expect("account-end", strcmp(test_view.edit_end.text, "11:00") == 0);
	test_expect("account-date", strcmp(test_view.edit_date.text, "2026-10-08") == 0);
	test_expect("account-notes", strcmp(test_view.edit_text.text, "Daily notes") == 0);
	test_expect("account-calendar", strcmp(test_view.edit_calendar_name, "Work") == 0);

	/* This turn only, with the title changed. */
	kl_field_set(&test_view.edit_title, "Sync");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_ONE);
	wish = test_account_wish();
	test_expect("account-wish-kind", wish != NULL && wish->kind == CAL_WISH_EDIT && wish->reach == CE_REACH_ONE);
	test_expect("account-wish-where", wish != NULL && strcmp(wish->calendar, "acc/work") == 0 && wish->key != NULL && strcmp(wish->key, "key1") == 0 && wish->etag != NULL && strcmp(wish->etag, "etag1") == 0 && strcmp(wish->name, "20261008T100000") == 0);
	test_expect("account-wish-values", wish != NULL && wish->fields == CE_F_TITLE && wish->event != NULL && strcmp(wish->event->title, "Sync") == 0 && strcmp(wish->event->place, "Room") == 0);
	test_expect("account-wish-rest", wish != NULL && wish->tell == 0 && wish->rule[0] == '\0');
	same = wish != NULL && wish->group != NULL && ce_group_same(wish->group, group);
	test_expect("account-wish-opened", same);
	cal_wish_free(wish);
	test_expect("account-waits", test_view.editing && test_view.edit_waits);
	test_picture("account-waits");
	cal_view_wish_done(&test_view, 0, 0, test_now);
	test_frame();
	test_expect("account-saved", !test_view.editing && strcmp(test_view.notice, "Event saved.") == 0);
	files = test_read("Work", &count);
	test_expect("account-no-local-file", count == 0U && files[0] == '\0');

	/* Every turn: the same key, with the reach said. */
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	kl_field_set(&test_view.edit_place, "Hall");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	wish = test_account_wish();
	test_expect("account-wish-all", wish != NULL && wish->reach == CE_REACH_ALL && wish->fields == CE_F_PLACE && strcmp(wish->key, "key1") == 0);
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, 0, 0, test_now);
	test_frame();

	/* A save that changes nothing keeps no change and closes. */
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	test_press(CAL_ID_EDIT_SAVE);
	wish = test_account_wish();
	test_expect("account-unchanged", wish == NULL && !test_view.editing);
	cal_wish_free(wish);
	ce_group_free(group);
}

/* What may not be changed cannot be pressed, and a click, Tab and a key change none of it. */
static void
test_account_can(
	void)
{
	struct ce_group *group;
	struct kl_rect rect;
	char name[32];
	unsigned mask;
	unsigned can;
	unsigned i;
	int found;
	int good;

	group = test_account_group(TEST_ACCOUNT_SERIES);
	for (mask = 0U; mask < 8U; mask++) {
		can = 0U;
		if ((mask & 1U) != 0U)
			can |= CE_CAN_CHANGE | CE_CAN_ALARM;
		if ((mask & 2U) != 0U)
			can |= CE_CAN_WHEN;
		if ((mask & 4U) != 0U)
			can |= CE_CAN_NOTES | CE_CAN_DELETE;
		test_account_show(group, 8, can, 1, 1);
		(void)snprintf(name, sizeof(name), "account-can-%u", mask);
		test_picture(name);

		/* The widgets there are the ones allowed. */
		good = 1;
		found = test_find(CAL_ID_EDIT_TITLE, &rect);
		good = good && found == ((mask & 1U) != 0U);
		found = test_find(CAL_ID_EDIT_PLACE, &rect);
		good = good && found == ((mask & 1U) != 0U);
		found = test_find(CAL_ID_EDIT_ALERT, &rect);
		good = good && found == ((mask & 1U) != 0U);
		found = test_find(CAL_ID_EDIT_DATE, &rect);
		good = good && found == ((mask & 2U) != 0U);
		found = test_find(CAL_ID_EDIT_ALL_DAY, &rect);
		good = good && found == ((mask & 2U) != 0U);
		found = test_find(CAL_ID_EDIT_TEXT, &rect);
		good = good && found == ((mask & 4U) != 0U);
		found = test_find(CAL_ID_EDIT_DELETE, &rect);
		good = good && found == ((mask & 4U) != 0U);
		found = test_find(CAL_ID_EDIT_CALENDAR, &rect);
		good = good && !found;
		found = test_find(CAL_ID_EDIT_SAVE, &rect);
		good = good && found == (mask != 0U);
		(void)snprintf(name, sizeof(name), "account-can-widgets-%u", mask);
		test_expect(name, good);

		/* Tab about and type: nothing not allowed is changed. */
		for (i = 0U; i < 12U; i++) {
			test_key(TEST_KEY_TAB, 0U);
			test_key(TEST_KEY_A, 0U);
		}
		good = 1;
		if ((mask & 1U) == 0U)
			good = good && strcmp(test_view.edit_title.text, "Standup") == 0 && strcmp(test_view.edit_place.text, "Room") == 0;
		if ((mask & 2U) == 0U)
			good = good && strcmp(test_view.edit_date.text, "2026-10-08") == 0 && strcmp(test_view.edit_start.text, "10:00") == 0;
		if ((mask & 4U) == 0U)
			good = good && strcmp(test_view.edit_text.text, "Daily notes") == 0;
		(void)snprintf(name, sizeof(name), "account-can-keys-%u", mask);
		test_expect(name, good);
		(void)editor_escape(&test_view);
		test_view.editing = 0;
		test_frame();
	}

	/* A calendar only read, and a meeting, are only looked at. */
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 0, 1);
	test_picture("account-read-only");
	found = test_find(CAL_ID_EDIT_SAVE, &rect);
	good = !found;
	found = test_find(CAL_ID_EDIT_TITLE, &rect);
	test_expect("account-read-only", good && !found && test_view.edit_may == 0U);
	test_press(CAL_ID_EDIT_CANCEL);
	test_expect("account-read-only-close", !test_view.editing);
	group->master->marks |= CE_TELLS_CHANGE;
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	test_picture("account-meeting");
	found = test_find(CAL_ID_EDIT_SAVE, &rect);
	test_expect("account-meeting-changeable", found && test_view.edit_may != 0U);
	test_press(CAL_ID_EDIT_CANCEL);
	ce_group_free(group);
}

/* A change that could not be put keeps the editor with what was typed; a half one closes and says so. */
static void
test_account_errors(
	void)
{
	static const int errors[6] = { ENOSPC, ENOENT, ESTALE, EACCES, EMSGSIZE, ENOTSUP };
	static const char *const words[6] = {
		"There is no room left to keep the event.",
		"This account was removed.",
		"This event was changed elsewhere. Open it again.",
		"This event cannot be changed that way here.",
		"The details are too long to keep.",
		"This event cannot be changed that way here.",
	};
	struct ce_group *group;
	struct cal_wish *wish;
	char name[32];
	size_t i;
	int good;

	group = test_account_group(TEST_ACCOUNT_SERIES);
	for (i = 0U; i < 6U; i++) {
		test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
		kl_field_set(&test_view.edit_title, "Typed");
		test_frame();
		test_press(CAL_ID_EDIT_SAVE);
		test_press(CAL_ID_EDIT_ONE);
		wish = test_account_wish();
		good = wish != NULL;
		cal_wish_free(wish);
		cal_view_wish_done(&test_view, errors[i], 0, test_now);
		test_frame();
		good = good && test_view.editing && !test_view.edit_waits && strcmp(test_view.edit_title.text, "Typed") == 0;
		good = good && strcmp(test_view.notice, words[i]) == 0;
		if (i == 0U)
			test_picture("account-error");

		/* It can be saved again. */
		test_press(CAL_ID_EDIT_SAVE);
		test_press(CAL_ID_EDIT_ONE);
		wish = test_account_wish();
		good = good && wish != NULL && strcmp(wish->event->title, "Typed") == 0;
		cal_wish_free(wish);
		cal_view_wish_done(&test_view, 0, 0, test_now);
		test_frame();
		(void)snprintf(name, sizeof(name), "account-error-%zu", i);
		test_expect(name, good && !test_view.editing);
	}

	/* This and later: the old one could not be cut short. */
	test_account_show(group, 15, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	kl_field_set(&test_view.edit_title, "Later");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_LATER);
	wish = test_account_wish();
	good = wish != NULL && wish->reach == CE_REACH_LATER;
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, 0, 1, test_now);
	test_frame();
	good = good && !test_view.editing;
	test_expect("account-half", good && strcmp(test_view.notice, "The new repeat was made, but the old one could not be cut short.") == 0);

	/* A removal, and one that failed. */
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	test_press(CAL_ID_EDIT_DELETE);
	test_press(CAL_ID_EDIT_ONE);
	wish = test_account_wish();
	good = wish != NULL && wish->kind == CAL_WISH_REMOVE && wish->event == NULL && wish->reach == CE_REACH_ONE;
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, EIO, 0, test_now);
	test_frame();
	good = good && test_view.editing && strcmp(test_view.notice, "It could not be deleted.") == 0;
	test_press(CAL_ID_EDIT_DELETE);
	test_press(CAL_ID_EDIT_ONE);
	wish = test_account_wish();
	good = good && wish != NULL;
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, 0, 0, test_now);
	test_frame();
	test_expect("account-delete", good && !test_view.editing && strcmp(test_view.notice, "Deleted.") == 0);
	ce_group_free(group);
}

/* A new event may go into an account's calendar that can be written, or stay here as before. */
static void
test_account_new(
	void)
{
	struct cal_wish *wish;
	struct cal_date date;
	struct kl_rect rect;
	const char *files;
	unsigned count;
	int found;
	int good;

	test_account_calendars();
	date.year = 2026;
	date.month = 10;
	date.day = 9;

	/* Only calendars that can be written are offered. */
	editor_new(&test_view, CAL_WORK, &date);
	test_frame();
	test_press(CAL_ID_EDIT_CALENDAR);
	test_picture("account-calendars");
	found = test_find(CAL_ID_EDIT_ACCOUNT + 0U, &rect);
	good = found;
	found = test_find(CAL_ID_EDIT_ACCOUNT + 1U, &rect);
	good = good && !found;
	found = test_find(CAL_ID_EDIT_ACCOUNT + 2U, &rect);
	test_expect("account-new-choices", good && found);
	test_press(CAL_ID_EDIT_ACCOUNT + 0U);
	kl_field_set(&test_view.edit_title, "Lunch");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	wish = test_account_wish();
	test_expect("account-new-wish", wish != NULL && wish->kind == CAL_WISH_CREATE && strcmp(wish->calendar, "acc/work") == 0 && wish->key == NULL && wish->group == NULL);
	test_expect("account-new-zone", wish != NULL && strcmp(wish->event->start.zone_name, "Asia/Tokyo") == 0 && wish->event->start.clock.hour == 9);
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, 0, 0, test_now);
	test_frame();
	test_expect("account-new-saved", !test_view.editing && strcmp(test_view.notice, "Event saved.") == 0);

	/* A calendar here keeps the file as before. */
	editor_new(&test_view, CAL_WORK, &date);
	test_frame();
	kl_field_set(&test_view.edit_title, "Here");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	wish = test_account_wish();
	files = test_read("Work", &count);
	test_expect("account-new-local", wish == NULL && count == 1U && strstr(files, "SUMMARY:Here\r\n") != NULL && !test_view.editing);
	cal_wish_free(wish);

	/* Where alerts are only before the start, the page has none after it. */
	editor_new(&test_view, CAL_WORK, &date);
	test_frame();
	test_press(CAL_ID_EDIT_ALL_DAY);
	test_press(CAL_ID_EDIT_ALERT);
	test_press(CAL_ID_EDIT_OPTION + 1U);
	good = test_view.edit_alarm == -540;
	test_press(CAL_ID_EDIT_CALENDAR);
	test_press(CAL_ID_EDIT_ACCOUNT + 0U);
	test_expect("account-alarm-dropped", good && test_view.edit_alarm == CAL_ALARM_NONE);
	test_press(CAL_ID_EDIT_ALERT);
	test_picture("account-alerts");
	found = test_find(CAL_ID_EDIT_OPTION + 1U, &rect);
	good = !found;
	found = test_find(CAL_ID_EDIT_OPTION + 2U, &rect);
	test_expect("account-alarm-choices", good && found);
	test_press(CAL_ID_EDIT_BACK);
	test_press(CAL_ID_EDIT_CANCEL);

	/* A zone without a name: no new repeat in an account, one here. */
	setenv("TZ", "XYZ-9", 1);
	(void)ce_zone_system_again();
	editor_new(&test_view, CAL_WORK, &date);
	test_frame();
	test_press(CAL_ID_EDIT_CALENDAR);
	test_press(CAL_ID_EDIT_ACCOUNT + 0U);
	kl_field_set(&test_view.edit_title, "Weekly");
	test_frame();
	test_press(CAL_ID_EDIT_REPEAT);
	test_press(CAL_ID_EDIT_OPTION + CAL_REPEAT_WEEKLY);
	test_press(CAL_ID_EDIT_BACK);
	test_press(CAL_ID_EDIT_SAVE);
	wish = test_account_wish();
	test_picture("account-zone");
	test_expect("account-unnamed-refused", wish == NULL && test_view.editing && strcmp(test_view.notice, "Choose a time zone in Settings to repeat this event.") == 0);
	cal_wish_free(wish);

	/* Once: kept as a moment of UTC. */
	test_press(CAL_ID_EDIT_REPEAT);
	test_press(CAL_ID_EDIT_OPTION + CAL_REPEAT_NEVER);
	test_press(CAL_ID_EDIT_SAVE);
	wish = test_account_wish();
	test_expect("account-unnamed-once", wish != NULL && strcmp(wish->event->start.zone_name, "UTC") == 0 && wish->event->start.clock.hour == 0 && wish->rule[0] == '\0');
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, 0, 0, test_now);
	test_frame();
	editor_new(&test_view, CAL_FAMILY, &date);
	test_frame();
	kl_field_set(&test_view.edit_title, "Home");
	test_frame();
	test_press(CAL_ID_EDIT_REPEAT);
	test_press(CAL_ID_EDIT_OPTION + CAL_REPEAT_WEEKLY);
	test_press(CAL_ID_EDIT_BACK);
	test_press(CAL_ID_EDIT_SAVE);
	files = test_read("Family", &count);
	test_expect("account-unnamed-local", count == 1U && strstr(files, "RRULE:") != NULL && !test_view.editing);
	setenv("TZ", "Asia/Tokyo", 1);
	(void)ce_zone_system_again();
	cal_model_join(NULL);
}

/* Closing while waiting keeps nothing of the answer that comes. */
static void
test_account_waiting(
	void)
{
	struct ce_group *group;
	struct cal_wish *wish;
	int good;

	group = test_account_group(TEST_ACCOUNT_SERIES);
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	kl_field_set(&test_view.edit_title, "Gone");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_ONE);
	wish = test_account_wish();
	good = wish != NULL && test_view.edit_waits;
	cal_wish_free(wish);
	test_key(KL_KEY_ESC, 0U);
	good = good && !test_view.editing;
	test_view.notice[0] = '\0';
	cal_view_wish_done(&test_view, ESTALE, 0, test_now);
	test_frame();
	test_expect("account-escape-while-waiting", good && !test_view.editing && test_view.notice[0] == '\0');
	ce_group_free(group);
}

/* A meeting is changed or removed only after who is told is answered. */
static void
test_account_asks(
	void)
{
	struct ce_group *group;
	struct cal_wish *wish;
	struct kl_rect rect;
	int found;
	int error;

	/* A new time: the question, no wish until Continue, which tells. */
	group = test_account_meeting(TEST_MEETING_HOST);
	test_account_show(group, 8, group->master->can, 1, 1);
	kl_field_set(&test_view.edit_start, "11:00");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	wish = test_account_wish();
	found = test_find(CAL_ID_EDIT_CONTINUE, &rect);
	test_expect("ask-change", wish == NULL && found && test_view.edit_confirm == CAL_ASK_TELL && test_view.edit_question.what == CAL_TELL_CHANGE && test_view.edit_question.people == 2U);
	cal_wish_free(wish);
	test_picture("tell-change");
	error = kl_tr_open_directory("userland/desktop/locale", "calendar", "ja");
	test_expect("ask-catalog", error == 0);
	test_frame();
	test_picture("tell-change-ja");
	kl_tr_close();
	test_frame();
	test_press(CAL_ID_EDIT_CONTINUE);
	wish = test_account_wish();
	test_expect("ask-continue", wish != NULL && wish->kind == CAL_WISH_EDIT && wish->reach == CE_REACH_ALL && wish->tell == 1);
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, 0, 0, test_now);
	test_frame();

	/* Cancel keeps what was typed and makes no wish; the next save asks again. */
	test_account_show(group, 8, group->master->can, 1, 1);
	kl_field_set(&test_view.edit_start, "11:00");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	test_press(CAL_ID_EDIT_KEEP);
	wish = test_account_wish();
	test_expect("ask-keep", wish == NULL && test_view.editing && test_view.edit_confirm == CAL_ASK_NONE && strcmp(test_view.edit_start.text, "11:00") == 0 && test_view.edit_agreed == 0U);
	cal_wish_free(wish);

	/* A further change after the answer is asked about again. */
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_ONE);
	test_press(CAL_ID_EDIT_CONTINUE);
	wish = test_account_wish();
	test_expect("ask-one", wish != NULL && wish->reach == CE_REACH_ONE && wish->tell == 1);
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, ENOSPC, 0, test_now);
	test_frame();
	kl_field_set(&test_view.edit_title, "Again");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_ONE);
	wish = test_account_wish();
	test_expect("ask-again", wish == NULL && test_view.edit_confirm == CAL_ASK_TELL);
	cal_wish_free(wish);
	test_key(KL_KEY_ESC, 0U);
	test_expect("ask-escape", test_view.editing && test_view.edit_confirm == CAL_ASK_NONE && test_view.edit_agreed == 0U);
	test_view.editing = 0;
	test_frame();

	/* One's own meeting removed: the others are told it is canceled. */
	test_account_show(group, 8, group->master->can, 1, 1);
	test_press(CAL_ID_EDIT_DELETE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	wish = test_account_wish();
	found = test_find(CAL_ID_EDIT_QUIET, &rect);
	test_expect("ask-cancel-meeting", wish == NULL && !found && test_view.edit_question.what == CAL_TELL_CANCEL);
	cal_wish_free(wish);
	test_picture("tell-cancel");
	test_press(CAL_ID_EDIT_TELL);
	wish = test_account_wish();
	test_expect("ask-cancel-held", wish == NULL && !test_view.editing && test_view.undo.kind == CAL_UNDO_ACCOUNT);
	wish = test_held_wish();
	test_expect("ask-cancel-tells", wish != NULL && wish->kind == CAL_WISH_REMOVE && wish->tell == 1);
	cal_wish_free(wish);
	cal_view_held_done(&test_view, 0, test_now);
	test_frame();
	ce_group_free(group);

	/* An invitation removed, without telling the organizer. */
	group = test_account_meeting(TEST_MEETING_INVITED);
	test_account_show(group, 8, group->master->can, 1, 1);
	test_press(CAL_ID_EDIT_DELETE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	found = test_find(CAL_ID_EDIT_QUIET, &rect);
	test_expect("ask-decline", found && test_view.edit_question.what == CAL_TELL_DECLINE);
	test_picture("tell-decline");
	error = kl_tr_open_directory("userland/desktop/locale", "calendar", "ja");
	test_expect("ask-catalog-decline", error == 0);
	test_frame();
	test_picture("tell-decline-ja");
	kl_tr_close();
	test_frame();
	test_press(CAL_ID_EDIT_QUIET);
	wish = test_held_wish();
	test_expect("ask-decline-quiet", wish != NULL && wish->kind == CAL_WISH_REMOVE && wish->tell == 0);
	cal_wish_free(wish);
	cal_view_held_done(&test_view, 0, test_now);
	test_frame();
	ce_group_free(group);
}

/* An account's new repeat says in one page what goes back and what does not carry over. */
static void
test_account_lost(
	void)
{
	struct ce_group *group;
	struct cal_wish *wish;
	int error;

	group = test_account_group(TEST_ACCOUNT_CHANGED);
	group->master->more = CE_MORE_ATTACHMENTS;
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	test_press(CAL_ID_EDIT_REPEAT);
	test_press(CAL_ID_EDIT_OPTION + CAL_REPEAT_MONTHLY_DAY);
	test_press(CAL_ID_EDIT_BACK);
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_LATER);
	test_expect("account-lost", test_view.edit_confirm == CAL_ASK_LOST && test_view.edit_lost_changed == 2U && test_view.edit_lost_gone == 0U);
	test_picture("account-lost");
	error = kl_tr_open_directory("userland/desktop/locale", "calendar", "ja");
	test_expect("account-lost-catalog", error == 0);
	test_frame();
	test_picture("account-lost-ja");
	kl_tr_close();
	test_frame();
	test_press(CAL_ID_EDIT_CONTINUE);
	wish = test_account_wish();
	test_expect("account-lost-continued", wish != NULL && wish->reach == CE_REACH_LATER && (wish->fields & CE_F_RULE) != 0U && wish->tell == 0);
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, 0, 0, test_now);
	test_frame();
	ce_group_free(group);

	/* A new title alone keeps the changed turns on the new rule, which the new series does not take. */
	group = test_account_group(TEST_ACCOUNT_CHANGED);
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	kl_field_set(&test_view.edit_title, "Sync");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_LATER);
	test_expect("account-lost-title", test_view.edit_confirm == CAL_ASK_LOST && test_view.edit_lost_changed == 2U && test_view.edit_lost_gone == 0U);
	test_view.editing = 0;
	test_frame();
	ce_group_free(group);
}

/* Formatted details say a change removes the formatting once touched; only a secure web page is offered. */
static void
test_account_body(
	void)
{
	static const char *const links[6] = {
		"https://outlook.example.com/calendar/item?id=1",
		"http://outlook.example.com/calendar/item",
		"file:///etc/passwd",
		"https:///nowhere",
		"https://a b.example.com/",
		NULL,
	};
	struct ce_group *group;
	struct cal_wish *wish;
	struct kl_rect rect;
	char name[32];
	char link[4096];
	size_t i;
	int found;
	int taken;

	/* An unchanged body is not sent again. */
	group = test_account_group(TEST_ACCOUNT_SERIES);
	group->master->marks |= CE_NOTES_RICH;
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	test_expect("rich-untouched", !test_view.edit_notes_touched);
	test_press(CAL_ID_EDIT_TEXT);
	test_frame();
	test_expect("rich-touched", test_view.edit_notes_touched && test_view.edit_may != 0U);
	test_picture("account-rich");
	kl_field_set(&test_view.edit_title, "Sync");
	test_frame();
	test_press(CAL_ID_EDIT_SAVE);
	test_press(CAL_ID_EDIT_ONE);
	wish = test_account_wish();
	test_expect("rich-notes-kept", wish != NULL && wish->fields == CE_F_TITLE);
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, 0, 0, test_now);
	test_frame();
	ce_group_free(group);

	/* The row of the event's web page, only for a secure address of an event with attachments or a meeting online. */
	for (i = 0U; i < 6U; i++) {
		group = test_account_group(TEST_ACCOUNT_SERIES);
		group->master->more = CE_MORE_ONLINE;
		if (links[i] != NULL) {
			free(group->master->link);
			group->master->link = strdup(links[i]);
		}
		test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
		found = test_find(CAL_ID_EDIT_WEB, &rect);
		(void)snprintf(name, sizeof(name), "web-row-%zu", i);
		test_expect(name, found == (i == 0U));
		if (i == 0U) {
			test_picture("account-web");
			test_press(CAL_ID_EDIT_WEB);
			link[0] = '\0';
			taken = cal_view_take_link(&test_view, link, sizeof(link));
			test_expect("web-taken", taken && strcmp(link, links[0]) == 0);
			taken = cal_view_take_link(&test_view, link, sizeof(link));
			test_expect("web-taken-once", !taken);
		}
		test_view.editing = 0;
		test_frame();
		ce_group_free(group);
	}

	/* Without attachments or a meeting online there is no row. */
	group = test_account_group(TEST_ACCOUNT_SERIES);
	free(group->master->link);
	group->master->link = strdup(links[0]);
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	found = test_find(CAL_ID_EDIT_WEB, &rect);
	test_expect("web-row-none", !found);
	test_view.editing = 0;
	test_frame();
	ce_group_free(group);
}

/* The account's weekly series as a meeting of the table: one's own, or one invited to. */
static struct ce_group *
test_account_meeting(
	int meeting)
{
	struct ce_group *group;
	struct ce_event *master;

	group = test_account_group(TEST_ACCOUNT_SERIES);
	master = group->master;
	master->marks |= CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM;
	if (meeting == TEST_MEETING_INVITED) {
		test_person(master, "Ann", "ann@example.com", 0, 1);
		test_person(master, "Me", "me@example.com", 1, 0);
		master->answer = CE_ANSWER_YES;
		master->can = CE_CAN_ANSWER | CE_CAN_ALARM | CE_CAN_DELETE | CE_CAN_QUIET | CE_CAN_QUIET_ONE;
	} else {
		test_person(master, "Me", "me@example.com", 1, 1);
		test_person(master, "Ann", "ann@example.com", 0, 0);
		test_person(master, "Bob", "bob@example.com", 0, 0);
		master->answer = CE_ANSWER_HOST;
		master->can = CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM;
	}

	return group;
}

/* An invitation is answered with one press; a series asks for which turns first. */
static void
test_account_answer(
	void)
{
	static const uint32_t reaches[2] = { CAL_ID_EDIT_ANSWER_ONE, CAL_ID_EDIT_ANSWER_ALL };
	struct ce_group *group;
	struct cal_wish *wish;
	struct kl_rect rect;
	struct kl_rect text;
	char name[32];
	int height;
	int found;
	int good;
	int at;

	/* A single meeting: one wish, the editor stays, and the answer shows. */
	group = test_invitation(TEST_ACCOUNT_ONCE, 2U);
	test_account_show(group, 8, CE_CAN_ANSWER | CE_CAN_ALARM | CE_CAN_DELETE, 1, 1);
	found = test_find(CAL_ID_EDIT_ANSWER, &rect);
	found = found && test_find(CAL_ID_EDIT_ANSWER + 1U, &rect);
	found = found && test_find(CAL_ID_EDIT_ANSWER + 2U, &rect);
	test_expect("answer-buttons", found);
	test_picture("answer");
	test_picture_in("ja", "answer-ja");
	test_picture_in("de", "answer-de");
	test_press(CAL_ID_EDIT_ANSWER);
	wish = test_account_wish();
	test_expect("answer-wish", wish != NULL && wish->kind == CAL_WISH_ANSWER && wish->answer == CE_ANSWER_YES && wish->name[0] == '\0' && wish->key != NULL);
	cal_wish_free(wish);
	found = test_find(CAL_ID_EDIT_ANSWER + 2U, &rect);
	test_expect("answer-waits", !found && test_view.edit_waits && test_view.editing);
	cal_view_wish_done(&test_view, 0, 0, test_now);
	test_frame();
	test_expect("answer-done", test_view.editing && !test_view.edit_waits && test_view.edit_values->answer == CE_ANSWER_YES && strcmp(test_view.notice, "Your answer will be sent.") == 0);
	test_picture("answer-done");
	test_press(CAL_ID_EDIT_ANSWER);
	wish = test_account_wish();
	test_expect("answer-same", wish == NULL && !test_view.edit_waits);
	cal_wish_free(wish);
	test_press(CAL_ID_EDIT_ANSWER + 1U);
	wish = test_account_wish();
	test_expect("answer-again", wish != NULL && wish->answer == CE_ANSWER_MAYBE);
	cal_wish_free(wish);
	cal_view_wish_done(&test_view, ESTALE, 0, test_now);
	test_frame();
	test_expect("answer-stale", test_view.editing && test_view.edit_values->answer == CE_ANSWER_YES && strcmp(test_view.notice, "This event was changed elsewhere. Open it again.") == 0);
	test_view.editing = 0;
	test_frame();
	ce_group_free(group);

	/* A series: the turns first, then the wish; an edit not saved stays. */
	for (at = 0; at < 2; at++) {
		group = test_invitation(TEST_ACCOUNT_SERIES, 2U);
		test_account_show(group, 8, CE_CAN_ANSWER | CE_CAN_CHANGE, 1, 1);
		kl_field_set(&test_view.edit_title, "Unsaved");
		test_frame();
		test_press(CAL_ID_EDIT_ANSWER + 2U);
		wish = test_account_wish();
		test_expect("answer-asks", wish == NULL && test_view.edit_confirm == CAL_ASK_ANSWER);
		cal_wish_free(wish);
		if (at == 0) {
			test_picture("answer-ask");
			test_picture_in("ja", "answer-ask-ja");
		}
		test_press(reaches[at]);
		wish = test_account_wish();
		good = wish != NULL && wish->kind == CAL_WISH_ANSWER && wish->answer == CE_ANSWER_NO;
		if (at == 0)
			good = good && wish->reach == CE_REACH_ONE && strcmp(wish->name, "20261008T100000") == 0;
		else
			good = good && wish->reach == CE_REACH_ALL && wish->name[0] == '\0';
		(void)snprintf(name, sizeof(name), "answer-reach-%d", at);
		test_expect(name, good);
		cal_wish_free(wish);
		cal_view_wish_done(&test_view, 0, 0, test_now);
		test_frame();
		(void)snprintf(name, sizeof(name), "answer-kept-%d", at);
		test_expect(name, test_view.editing && strcmp(test_view.edit_title.text, "Unsaved") == 0 && test_view.edit_values->answer == CE_ANSWER_NO);
		test_view.editing = 0;
		test_frame();
		ce_group_free(group);
	}

	/* A calendar only read shows the people but no buttons. */
	group = test_invitation(TEST_ACCOUNT_ONCE, 2U);
	test_account_show(group, 8, CE_CAN_ANSWER, 0, 1);
	found = test_find(CAL_ID_EDIT_ANSWER, &rect);
	test_expect("answer-read-only", !found && test_view.edit_meeting_room != 0);
	test_picture("answer-read-only");
	test_view.editing = 0;
	test_frame();
	ce_group_free(group);

	/* One's own meeting takes no answer. */
	group = test_account_meeting(TEST_MEETING_HOST);
	test_account_show(group, 8, group->master->can | CE_CAN_ANSWER, 1, 1);
	found = test_find(CAL_ID_EDIT_ANSWER, &rect);
	test_expect("answer-mine", !found && test_view.edit_meeting_room != 0);
	test_picture("answer-mine");
	test_view.editing = 0;
	test_frame();
	ce_group_free(group);

	/* An event with no one else keeps the details as tall as a local one's. */
	test_new_store("alone");
	test_put("Work", "a", "SUMMARY:Alone\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\n");
	test_open_turn(2026, 10, 8);
	found = test_find(CAL_ID_EDIT_TEXT, &text);
	height = text.height;
	test_view.editing = 0;
	test_frame();
	group = test_account_group(TEST_ACCOUNT_ONCE);
	test_account_show(group, 8, CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM, 1, 1);
	found = found && test_find(CAL_ID_EDIT_TEXT, &text);
	test_expect("alone-height", found && text.height == height && test_view.edit_meeting_room == 0);
	test_view.editing = 0;
	test_frame();
	ce_group_free(group);
}

/* Many invited: six are named, and the rest are on their own page with those the service keeps. */
static void
test_account_people(
	void)
{
	struct ce_group *group;
	struct kl_rect rect;
	int found;

	group = test_invitation(TEST_ACCOUNT_ONCE, 9U);
	group->master->people_all = (unsigned)group->master->person_count + 3U;
	test_account_show(group, 8, CE_CAN_ANSWER, 1, 1);
	test_picture("people");
	test_picture_in("ja", "people-ja");
	test_picture_in("de", "people-de");
	found = test_find(CAL_ID_EDIT_PEOPLE, &rect);
	test_expect("people-more", found);
	test_press(CAL_ID_EDIT_PEOPLE);
	found = test_find(CAL_ID_EDIT_BACK, &rect);
	test_expect("people-page", found);
	test_picture("people-all");
	test_picture_in("ja", "people-all-ja");
	test_press(CAL_ID_EDIT_BACK);
	found = test_find(CAL_ID_EDIT_PEOPLE, &rect);
	test_expect("people-back", found && test_view.editing);
	test_view.editing = 0;
	test_frame();
	ce_group_free(group);
}

/* The buttons under an event do not overlap, or leave the panel, in any language's words. */
static void
test_case_buttons(
	void)
{
	static const char *const languages[6] = { "", "ja", "de", "es", "fr", "zh" };
	static const uint32_t ids[3] = { CAL_ID_EDIT_DELETE, CAL_ID_EDIT_CANCEL, CAL_ID_EDIT_SAVE };
	struct kl_rect rects[3];
	struct kl_rect title;
	char name[32];
	size_t at;
	int error;
	int found;
	int good;
	int one;
	int two;

	test_new_store("buttons");
	test_put("Work", "a", "SUMMARY:Alone\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\n");
	test_open_turn(2026, 10, 8);
	for (at = 0U; at < 6U; at++) {
		if (languages[at][0] != '\0') {
			error = kl_tr_open_directory("userland/desktop/locale", "calendar", languages[at]);
			test_expect("buttons-catalog", error == 0);
		}
		test_view.again = 1;
		test_frame();
		found = test_find(CAL_ID_EDIT_TITLE, &title);
		good = found;
		for (one = 0; one < 3; one++) {
			found = test_find(ids[one], &rects[one]);
			good = good && found && rects[one].x >= title.x && rects[one].x + rects[one].width <= title.x + title.width;
		}
		for (one = 0; good && one < 3; one++) {
			for (two = one + 1; two < 3; two++)
				good = good && (rects[one].x + rects[one].width <= rects[two].x || rects[two].x + rects[two].width <= rects[one].x || rects[one].y + rects[one].height <= rects[two].y || rects[two].y + rects[two].height <= rects[one].y);
		}
		(void)snprintf(name, sizeof(name), "buttons-%s", languages[at][0] != '\0' ? languages[at] : "en");
		test_expect(name, good);
		(void)snprintf(name, sizeof(name), "buttons-%s", languages[at][0] != '\0' ? languages[at] : "en");
		test_picture(name);
		if (languages[at][0] != '\0')
			kl_tr_close();
	}
	test_view.editing = 0;
	test_frame();
}

/* Writes a picture of the frame in a language, and goes back to English. */
static void
test_picture_in(
	const char *language,
	const char *name)
{
	int error;

	error = kl_tr_open_directory("userland/desktop/locale", "calendar", language);
	test_expect(name, error == 0);
	test_frame();
	test_picture(name);
	kl_tr_close();
	test_frame();
}

/* An account's event of a body, the user invited by Sato with others of each answer. */
static struct ce_group *
test_invitation(
	const char *body,
	unsigned others)
{
	static const char *const names[9] = { "Tanaka", "Suzuki", "Ito", "Kato", "Watanabe", "Yamamoto", "Nakamura", "Kobayashi", "Yoshida" };
	static const unsigned answers[4] = { CE_ANSWER_YES, CE_ANSWER_MAYBE, CE_ANSWER_NO, CE_ANSWER_NONE };
	struct ce_group *group;
	struct ce_event *master;
	char mail[64];
	unsigned i;

	group = test_account_group(body);
	master = group->master;
	test_person(master, "Sato", "sato@example.com", 0, 1);
	test_person(master, "Me", "me@example.com", 1, 0);
	for (i = 0U; i < others && i < 9U; i++) {
		(void)snprintf(mail, sizeof(mail), "p%u@example.com", i);
		test_person(master, names[i], mail, 0, 0);
		master->people[master->person_count - 1U].answer = answers[i % 4U];
	}

	return group;
}

/* A series as an account's reader would hand it over, from one component's lines. */
static struct ce_group *
test_account_group(
	const char *body)
{
	struct ce_group **groups;
	struct ce_group *group;
	struct ce_ics *ics;
	char text[2048];
	size_t count;
	int error;

	(void)snprintf(text, sizeof(text), "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Test//EN\r\nBEGIN:VEVENT\r\nUID:acc1\r\nDTSTAMP:20260101T000000Z\r\n%sEND:VEVENT\r\nEND:VCALENDAR\r\n", body);
	error = ce_ics_read(text, strlen(text), &ics);
	if (error != 0)
		exit(2);
	error = ce_ics_groups(ics, &groups, &count);
	if (error != 0 || count == 0U)
		exit(2);
	error = ce_group_copy(groups[0], &group);
	if (error != 0)
		exit(2);
	ce_groups_free(groups, count);
	ce_ics_free(ics);

	return group;
}

/* Opens the editor on the turn of a day of October 2026 of an account's series, as a press on it would. */
static void
test_account_show(
	struct ce_group *group,
	int day,
	unsigned can,
	int can_write,
	int alarm_before)
{
	struct cal_opened opened;
	struct ce_time clock;
	int error;

	memset(&clock, 0, sizeof(clock));
	clock.year = 2026;
	clock.month = 10;
	clock.day = day;
	clock.hour = 10;
	error = ce_name_of(&clock, 0, test_view.open_name);
	if (error != 0)
		exit(2);
	test_view.open_marks = 0U;
	group->master->can = can;
	memset(&opened, 0, sizeof(opened));
	opened.group = group;
	opened.key = "key1";
	opened.etag = "etag1";
	opened.calendar = "acc/work";
	opened.calendar_name = "Work";
	opened.can_write = can_write;
	opened.alarm_before = alarm_before;
	cal_view_open(&test_view, &opened, test_now);
	test_frame();
}

/* The wish the window would take, or NULL. */
static struct cal_wish *
test_account_wish(
	void)
{
	struct cal_wish *wish;
	int taken;

	wish = NULL;
	taken = cal_view_take_wish(&test_view, &wish);
	if (!taken)
		return NULL;

	return wish;
}

/* The wish of a deletion held, once its time to be taken back ended. */
static struct cal_wish *
test_held_wish(
	void)
{
	test_now += 9000000U;
	(void)cal_view_undo_tick(&test_view, test_now);
	return test_account_wish();
}

/* A deletion is taken back: a file of this computer put back, an account's held and then not sent. */
static void
test_case_undo(
	void)
{
	static const char *const single = "SUMMARY:Ferry\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\n";
	static char before[65536];
	const char *after;
	struct ce_group *group;
	struct cal_wish *wish;
	unsigned count;
	unsigned may;
	int taken;

	/* The button puts the file back byte for byte. */
	test_new_store("undo-button");
	test_put("Work", "s", single);
	(void)snprintf(before, sizeof(before), "%s", test_read("Work", &count));
	test_open_turn(2026, 10, 8);
	test_press(CAL_ID_EDIT_DELETE);
	(void)test_read("Work", &count);
	test_expect("undo-offered", !test_view.editing && test_view.undo.kind == CAL_UNDO_STORE && count == 0U);
	test_picture("undo-offered");
	test_press(CAL_ID_UNDO);
	after = test_read("Work", &count);
	test_expect("undo-restored", test_view.undo.kind == CAL_UNDO_NONE && count == 1U && strcmp(after, before) == 0);

	/* Ctrl+Z does the same. */
	test_open_turn(2026, 10, 8);
	test_press(CAL_ID_EDIT_DELETE);
	test_key(44U, KL_MOD_CTRL);
	after = test_read("Work", &count);
	test_expect("undo-ctrl-z", test_view.undo.kind == CAL_UNDO_NONE && count == 1U && strcmp(after, before) == 0);

	/* After its time the offer is gone and the deletion stays. */
	test_open_turn(2026, 10, 8);
	test_press(CAL_ID_EDIT_DELETE);
	test_now += 9000000U;
	taken = cal_view_undo_tick(&test_view, test_now);
	test_key(44U, KL_MOD_CTRL);
	(void)test_read("Work", &count);
	test_expect("undo-ended", taken && test_view.undo.kind == CAL_UNDO_NONE && count == 0U);

	/* A file changed by another program since is left as it is, and the user told. */
	test_new_store("undo-changed");
	test_put("Work", "s", "SUMMARY:Ferry\r\nDTSTART:20261008T100000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\n");
	test_open_turn(2026, 10, 15);
	test_press(CAL_ID_EDIT_DELETE);
	test_press(CAL_ID_EDIT_ONE);
	test_expect("undo-turn-offered", test_view.undo.kind == CAL_UNDO_STORE);
	test_put_raw("Work", "s", "SUMMARY:Other\r\nDTSTART:20261008T100000\r\n");
	cal_view_undo(&test_view, test_now);
	test_frame();
	after = test_read("Work", &count);
	test_expect("undo-changed", strcmp(test_view.notice, "It was changed elsewhere, so it could not be brought back.") == 0 && strstr(after, "SUMMARY:Other") != NULL);
	cal_model_rescan();

	/* An account's event is held: taken back, nothing is ever sent. */
	may = CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM;
	group = test_account_group(TEST_ACCOUNT_SERIES);
	test_account_show(group, 8, may, 1, 1);
	test_press(CAL_ID_EDIT_DELETE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	wish = test_account_wish();
	test_expect("held-not-sent", wish == NULL && !test_view.editing && cal_view_conceals(&test_view, "acc/work", "key1") && !cal_view_conceals(&test_view, "acc/work", "key2"));
	test_press(CAL_ID_UNDO);
	test_now += 9000000U;
	(void)cal_view_undo_tick(&test_view, test_now);
	wish = test_account_wish();
	test_expect("held-undone", wish == NULL && !cal_view_conceals(&test_view, "acc/work", "key1"));

	/* Its time ends: one change, and hidden until the answer. */
	test_account_show(group, 8, may, 1, 1);
	test_press(CAL_ID_EDIT_DELETE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	wish = test_held_wish();
	test_expect("held-sent", wish != NULL && wish->held && wish->reach == CE_REACH_ALL && cal_view_conceals(&test_view, "acc/work", "key1"));
	cal_wish_free(wish);
	wish = test_account_wish();
	test_expect("held-once", wish == NULL);
	cal_view_held_done(&test_view, 0, test_now);
	test_expect("held-answered", !cal_view_conceals(&test_view, "acc/work", "key1"));

	/* The next deletion lets the one before go at once; the one after waits for the answer. */
	test_account_show(group, 8, may, 1, 1);
	test_press(CAL_ID_EDIT_DELETE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	test_account_show(group, 8, may, 1, 1);
	test_press(CAL_ID_EDIT_DELETE);
	test_press(CAL_ID_EDIT_DELETE_ALL);
	wish = test_account_wish();
	test_expect("held-next", wish != NULL && wish->held);
	cal_wish_free(wish);
	cal_view_undo_commit(&test_view);
	wish = test_account_wish();
	test_expect("held-waits-answer", wish == NULL && cal_view_held_waiting(&test_view));
	cal_view_held_done(&test_view, ESTALE, test_now);
	test_frame();
	test_expect("held-stale-told", strcmp(test_view.notice, "This event was changed elsewhere. Open it again.") == 0);
	wish = test_account_wish();
	test_expect("held-after-answer", wish != NULL && !cal_view_held_waiting(&test_view));
	cal_wish_free(wish);
	cal_view_held_done(&test_view, 0, test_now);
	test_frame();
	ce_group_free(group);
}

/* Joins the calendars of two accounts to the pictures: one only read among them. */
static void
test_account_calendars(
	void)
{
	struct cal_calendar calendars[3];
	struct cal_part *part;
	struct cal_days days;
	size_t i;

	memset(calendars, 0, sizeof(calendars));
	(void)snprintf(calendars[0].key, sizeof(calendars[0].key), "acc/work");
	(void)snprintf(calendars[0].name, sizeof(calendars[0].name), "Work");
	(void)snprintf(calendars[0].heading, sizeof(calendars[0].heading), "someone@example.com");
	(void)snprintf(calendars[1].key, sizeof(calendars[1].key), "acc/holidays");
	(void)snprintf(calendars[1].name, sizeof(calendars[1].name), "Holidays");
	(void)snprintf(calendars[1].heading, sizeof(calendars[1].heading), "someone@example.com");
	(void)snprintf(calendars[2].key, sizeof(calendars[2].key), "two/team");
	(void)snprintf(calendars[2].name, sizeof(calendars[2].name), "Team");
	(void)snprintf(calendars[2].heading, sizeof(calendars[2].heading), "other@example.com");
	for (i = 0U; i < 3U; i++) {
		calendars[i].color = KL_RGB(0x3a7bd5);
		calendars[i].shown = 1;
		calendars[i].can_write = i != 1U;
		calendars[i].alarm_before = i == 0U;
	}
	cal_model_days(&days);
	part = cal_part_make(&days, calendars, 3U, NULL, 0U);
	if (part == NULL)
		exit(2);
	cal_model_join(part);
}

/* What is asked of each meeting, for each thing done to it and each reach, against a table written by hand. */
static void
test_case_tell(
	void)
{
	/* For each meeting and thing done: what, the people, and quiet for this turn only, later and all. */
	static const struct {
		unsigned what;
		size_t people;
		int quiet[3];
	} expected[TEST_MEETINGS][TEST_DOINGS] = {
		/* One's own meeting with two others. */
		{ { CAL_TELL_CHANGE, 2U, { 0, 0, 0 } }, { CAL_TELL_ALARM, 2U, { 0, 0, 0 } }, { CAL_TELL_CANCEL, 2U, { 0, 0, 0 } } },
		/* An invitation that may be removed without telling. */
		{ { CAL_TELL_CHANGE, 2U, { 0, 0, 0 } }, { CAL_TELL_ALARM, 2U, { 0, 0, 0 } }, { CAL_TELL_DECLINE, 2U, { 1, 1, 1 } } },
		/* Another's meeting others may change; only the series can be removed quietly. */
		{ { CAL_TELL_CHANGE, 1U, { 0, 0, 0 } }, { CAL_TELL_ALARM, 1U, { 0, 0, 0 } }, { CAL_TELL_DECLINE, 1U, { 0, 1, 1 } } },
		/* Nobody else. */
		{ { CAL_TELL_NONE, 0U, { 0, 0, 0 } }, { CAL_TELL_NONE, 0U, { 0, 0, 0 } }, { CAL_TELL_NONE, 0U, { 0, 0, 0 } } },
		/* One's own series with a guest on one turn. */
		{ { CAL_TELL_CHANGE, 1U, { 0, 0, 0 } }, { CAL_TELL_ALARM, 1U, { 0, 0, 0 } }, { CAL_TELL_CANCEL, 1U, { 0, 0, 0 } } },
	};
	static const unsigned reaches[3] = { CE_REACH_ONE, CE_REACH_LATER, CE_REACH_ALL };
	struct cal_tell tell;
	struct ce_group *group;
	const char *turn;
	char name[48];
	unsigned fields;
	int meeting;
	int doing;
	int reach;
	int good;

	/* Every case of the table. */
	for (meeting = 0; meeting < TEST_MEETINGS; meeting++) {
		group = test_meeting(meeting);
		turn = TEST_GUEST_TURN;
		for (doing = 0; doing < TEST_DOINGS; doing++) {
			fields = CE_F_TITLE | CE_F_ALARMS;
			if (doing == TEST_DO_ALARM)
				fields = CE_F_ALARMS;
			if (doing == TEST_DO_REMOVE)
				fields = 0U;
			for (reach = 0; reach < 3; reach++) {
				memset(&tell, 0xff, sizeof(tell));
				cal_tell_of(group, reaches[reach], turn, doing == TEST_DO_REMOVE, fields, &tell);
				good = tell.what == expected[meeting][doing].what && tell.people == expected[meeting][doing].people && tell.quiet == expected[meeting][doing].quiet[reach];
				(void)snprintf(name, sizeof(name), "tell-%d-%d-%d", meeting, doing, reach);
				test_expect(name, good);
			}
		}
		ce_group_free(group);
	}

	/* A turn without the guest is told to nobody. */
	group = test_meeting(TEST_MEETING_GUEST);
	cal_tell_of(group, CE_REACH_ONE, "20261008T100000", 1, 0U, &tell);
	test_expect("tell-guest-other-turn", tell.what == CAL_TELL_NONE && tell.people == 0U);
	ce_group_free(group);

	/* People without an address are not counted; an address in both letters counts once. */
	group = test_meeting(TEST_MEETING_HOST);
	free(group->master->people[1].mail);
	group->master->people[1].mail = NULL;
	free(group->master->people[2].mail);
	group->master->people[2].mail = NULL;
	cal_tell_of(group, CE_REACH_ALL, "", 0, CE_F_TITLE, &tell);
	test_expect("tell-no-address", tell.what == CAL_TELL_CHANGE && tell.people == 0U);
	test_person(group->master, "Ann", "ann@example.com", 0, 0);
	test_person(group->master, "Ann", "ANN@example.com", 0, 0);
	cal_tell_of(group, CE_REACH_ALL, "", 0, CE_F_TITLE, &tell);
	test_expect("tell-address-once", tell.people == 1U);
	ce_group_free(group);
}

/* A series of an account as the table's meetings are. */
static struct ce_group *
test_meeting(
	int meeting)
{
	struct ce_group *group;
	struct ce_event *master;
	struct ce_event *change;
	unsigned marks;

	group = ce_group_new();
	if (group == NULL)
		exit(2);
	master = group->master;
	marks = CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM;
	master->can = CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM;
	switch (meeting) {
	case TEST_MEETING_HOST:
		test_person(master, "Me", "me@example.com", 1, 1);
		test_person(master, "Ann", "ann@example.com", 0, 0);
		test_person(master, "Bob", "bob@example.com", 0, 0);
		master->answer = CE_ANSWER_HOST;
		master->marks = marks;
		break;
	case TEST_MEETING_INVITED:
		test_person(master, "Ann", "ann@example.com", 0, 1);
		test_person(master, "Me", "me@example.com", 1, 0);
		test_person(master, "Bob", "bob@example.com", 0, 0);
		master->answer = CE_ANSWER_YES;
		master->marks = marks;
		master->can = CE_CAN_ANSWER | CE_CAN_ALARM | CE_CAN_DELETE | CE_CAN_QUIET | CE_CAN_QUIET_ONE;
		break;
	case TEST_MEETING_SHARED:
		test_person(master, "Ann", "ann@example.com", 0, 1);
		test_person(master, "Me", "me@example.com", 1, 0);
		master->marks = marks;
		master->can |= CE_CAN_QUIET;
		break;
	case TEST_MEETING_GUEST:
		group->changes = calloc(1U, sizeof(*group->changes));
		change = ce_event_new();
		if (group->changes == NULL || change == NULL)
			exit(2);
		group->changes[0] = change;
		group->change_count = 1U;
		(void)snprintf(change->original, sizeof(change->original), "%s", TEST_GUEST_TURN);
		test_person(change, "Me", "me@example.com", 1, 1);
		test_person(change, "Carl", "carl@example.com", 0, 0);
		change->marks = marks;
		change->can = master->can;
		break;
	default:
		break;
	}

	return group;
}

/* Adds a person to an event. */
static void
test_person(
	struct ce_event *event,
	const char *name,
	const char *mail,
	int self,
	int host)
{
	struct ce_person *people;
	struct ce_person *person;

	people = realloc(event->people, (event->person_count + 1U) * sizeof(*people));
	if (people == NULL)
		exit(2);
	event->people = people;
	person = &people[event->person_count];
	memset(person, 0, sizeof(*person));
	person->name = strdup(name);
	person->mail = strdup(mail);
	person->self = self;
	person->host = host;
	event->person_count++;
}

/* The marks that do not carry over, in words: each, all of them, and cut at a word, also in Japanese. */
static void
test_case_more(
	void)
{
	static const char *const words[8] = {
		"Attachments", "Online meeting", "Categories", "Color", "Private", "Shown as", "Formatted details", "Items of other apps",
	};
	char text[256];
	char name[32];
	size_t length;
	size_t at;
	int error;

	/* None, and each alone. */
	length = cal_more_words(0U, text, sizeof(text));
	test_expect("more-none", length == 0U && text[0] == '\0');
	for (at = 0U; at < 8U; at++) {
		length = cal_more_words(1U << at, text, sizeof(text));
		(void)snprintf(name, sizeof(name), "more-%zu", at);
		test_expect(name, strcmp(text, words[at]) == 0 && length == strlen(words[at]));
	}

	/* All of them, with the list's separator. */
	length = cal_more_words(0xffU, text, sizeof(text));
	test_expect("more-all", strcmp(text, "Attachments, Online meeting, Categories, Color, Private, Shown as, Formatted details, Items of other apps") == 0 && length == strlen(text));

	/* Cut at a word, with an ellipsis. */
	(void)cal_more_words(0xffU, text, 24U);
	test_expect("more-cut-first", strcmp(text, "Attachments\xe2\x80\xa6") == 0);
	(void)cal_more_words(0xffU, text, 40U);
	test_expect("more-cut-second", strcmp(text, "Attachments, Online meeting\xe2\x80\xa6") == 0);
	length = cal_more_words(CE_MORE_ATTACHMENTS | CE_MORE_ONLINE, text, 28U);
	test_expect("more-last-fits", strcmp(text, "Attachments, Online meeting") == 0 && length == 27U);
	length = cal_more_words(0xffU, text, 3U);
	test_expect("more-no-room", length == 0U && text[0] == '\0');

	/* Translated, cut the same way. */
	error = kl_tr_open_directory("userland/desktop/locale", "calendar", "ja");
	test_expect("more-catalog", error == 0);
	(void)cal_more_words(CE_MORE_ATTACHMENTS | CE_MORE_ONLINE | CE_MORE_CATEGORIES, text, sizeof(text));
	test_expect("more-ja", strcmp(text, "添付ファイル、オンライン会議、分類項目") == 0);
	(void)cal_more_words(CE_MORE_ATTACHMENTS | CE_MORE_ONLINE | CE_MORE_CATEGORIES, text, 40U);
	test_expect("more-ja-cut", strcmp(text, "添付ファイル\xe2\x80\xa6") == 0);
	kl_tr_close();
}

/* An event is copied: what the page asks of the feed, and what it does with the feed's answers. */
static void
test_case_copy(
	void)
{
	test_new_store("copy");
	test_account_calendars();
	test_view.copying.offered = 1;
	test_copy_local();
	test_copy_account();
	test_view.copying.offered = 0;
	test_view.editing = 0;
	test_frame();
}

/* This computer's event: a folder, a new one that goes again when the copy is not kept. */
static void
test_copy_local(
	void)
{
	struct kl_rect rect;
	struct cal_wish *wish;
	struct cal_date span[2];
	char path[1400];
	unsigned work;
	size_t length;
	FILE *file;
	int found;
	int good;
	int error;

	test_put("Work", "a", "SUMMARY:Alone\r\nDTSTART:20261008T100000\r\nDTEND:20261008T110000\r\n");
	test_put("Personal", "b", "SUMMARY:Other\r\nDTSTART:20261012T100000\r\nDTEND:20261012T110000\r\n");
	work = test_list("Personal");
	memset(span, 0, sizeof(span));
	test_open_turn(2026, 10, 8);
	test_press(CAL_ID_COPY_OPEN);
	test_picture("copy-places");
	test_picture_in("ja", "copy-places-ja");
	found = test_find(CAL_ID_COPY_ROW + CAL_LOCAL_MAX, &rect);
	test_expect("copy-account-row", found);
	found = test_find(CAL_ID_COPY_ROW + CAL_LOCAL_MAX + 1U, &rect);
	test_expect("copy-read-only-row", !found);

	/* A folder of this computer, with the event's file. */
	wish = test_copy_press(CAL_ID_COPY_ROW + work);
	length = wish != NULL ? strlen(wish->folder) : 0U;
	good = wish != NULL && wish->kind == CAL_WISH_COPY && length > 9U && strcmp(wish->folder + length - 9U, "/Personal") == 0;
	test_expect("copy-local-wish", good && wish->calendar[0] == '\0' && wish->agreed == 0 && wish->lacks == 0U);
	test_expect("copy-local-file", wish != NULL && wish->raw != NULL && strstr(wish->raw, "SUMMARY:Alone") != NULL && wish->group != NULL);
	cal_wish_free(wish);
	cal_view_copied(&test_view, 0, 0U, NULL, test_now);
	test_frame();
	test_expect("copy-said", strcmp(test_view.notice, "Copied to Personal.") == 0 && test_view.editing && test_view.edit_page == CAL_PAGE_MAIN);

	/* What it lacks is listed, and nothing more when cancelled; the new folder goes. */
	test_press(CAL_ID_COPY_OPEN);
	wish = test_copy_press(CAL_ID_COPY_NEW);
	test_expect("copy-new-folder", wish != NULL && test_is_folder("New Calendar"));
	cal_wish_free(wish);
	span[0].year = 2026;
	span[0].month = 9;
	span[1].year = 2027;
	span[1].month = 4;
	cal_view_copied(&test_view, EAGAIN, CE_COPY_CUT | CE_COPY_PEOPLE | CE_COPY_SPAN | CAL_COPY_OTHER, span, test_now);
	test_frame();
	test_picture("copy-lacks");
	test_picture_in("ja", "copy-lacks-ja");
	found = test_find(CAL_ID_COPY_AGREE, &rect);
	test_expect("copy-lacks-listed", found && test_is_folder("New Calendar"));
	test_press(CAL_ID_COPY_CANCEL);
	test_expect("copy-cancel", test_view.edit_page == CAL_PAGE_MAIN && !test_is_folder("New Calendar"));

	/* The way back does the same. */
	test_press(CAL_ID_COPY_OPEN);
	wish = test_copy_press(CAL_ID_COPY_NEW);
	cal_wish_free(wish);
	cal_view_copied(&test_view, EAGAIN, CE_COPY_PEOPLE, NULL, test_now);
	test_frame();
	test_press(CAL_ID_EDIT_BACK);
	test_expect("copy-back", test_view.edit_page == CAL_PAGE_MAIN && !test_is_folder("New Calendar"));

	/* A copy that cannot be written says so and leaves no folder. */
	test_press(CAL_ID_COPY_OPEN);
	wish = test_copy_press(CAL_ID_COPY_NEW);
	cal_wish_free(wish);
	cal_view_copied(&test_view, ENOSPC, 0U, NULL, test_now);
	test_frame();
	test_expect("copy-no-room", strcmp(test_view.notice, "There is no room left to keep the event.") == 0 && !test_is_folder("New Calendar"));

	/* Agreeing sends the same again with what was shown. */
	test_press(CAL_ID_COPY_OPEN);
	wish = test_copy_press(CAL_ID_COPY_NEW);
	cal_wish_free(wish);
	cal_view_copied(&test_view, EAGAIN, CE_COPY_MORE, NULL, test_now);
	test_frame();
	wish = test_copy_press(CAL_ID_COPY_AGREE);
	test_expect("copy-agreed", wish != NULL && wish->agreed == (int)CE_COPY_MORE && test_is_folder("New Calendar"));
	cal_wish_free(wish);
	cal_view_copied(&test_view, 0, 0U, NULL, test_now);
	test_frame();
	test_expect("copy-kept", strcmp(test_view.notice, "Copied to New Calendar.") == 0 && test_is_folder("New Calendar"));

	/* A folder something else came into meanwhile stays, with what came. */
	test_press(CAL_ID_COPY_OPEN);
	wish = test_copy_press(CAL_ID_COPY_NEW);
	cal_wish_free(wish);
	(void)snprintf(path, sizeof(path), "%s/New Calendar 2/came.ics", test_root);
	file = fopen(path, "wb");
	if (file == NULL)
		exit(2);
	fprintf(file, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:came\r\nDTSTAMP:20260101T000000Z\r\nDTSTART:20261020T100000\r\nSUMMARY:Came\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
	(void)fclose(file);
	cal_view_copied(&test_view, EAGAIN, CE_COPY_PEOPLE, NULL, test_now);
	test_frame();
	test_press(CAL_ID_COPY_CANCEL);
	error = access(path, F_OK);
	test_expect("copy-folder-filled-stays", test_is_folder("New Calendar 2") && error == 0);

	/* A change not saved is not copied, so nothing may be chosen. */
	test_press(CAL_ID_EDIT_TITLE);
	test_key(TEST_KEY_A, 0U);
	test_expect("copy-unsaved-changed", test_view.edit_changed);
	test_press(CAL_ID_COPY_OPEN);
	test_picture("copy-unsaved");
	found = test_find(CAL_ID_COPY_ROW + work, &rect);
	test_expect("copy-unsaved-row", !found);
	found = test_find(CAL_ID_COPY_NEW, &rect);
	test_expect("copy-unsaved-new", !found);
	test_press(CAL_ID_EDIT_BACK);
	test_view.editing = 0;
	test_frame();
}

/* An account's event, one only read, goes to this computer or an account; a repeat no rule holds only here. */
static void
test_copy_account(
	void)
{
	struct ce_group *group;
	struct cal_wish *wish;
	struct kl_rect rect;
	unsigned home;
	int found;
	int spans;

	home = test_list("Personal");
	group = test_account_group(TEST_ACCOUNT_ONCE);
	test_account_show(group, 8, 0U, 0, 0);
	found = test_find(CAL_ID_COPY_OPEN, &rect);
	test_expect("copy-read-only-event", found);
	test_picture("copy-button");
	test_picture_in("ja", "copy-button-ja");
	test_press(CAL_ID_COPY_OPEN);
	wish = test_copy_press(CAL_ID_COPY_ROW + CAL_LOCAL_MAX + 2U);
	test_expect("copy-account-wish", wish != NULL && wish->kind == CAL_WISH_COPY && strcmp(wish->calendar, "two/team") == 0 && wish->folder[0] == '\0' && strcmp(wish->source, "acc/work") == 0 && wish->key != NULL && strcmp(wish->key, "key1") == 0);
	cal_wish_free(wish);
	cal_view_copied(&test_view, 0, 0U, NULL, test_now);
	test_frame();
	test_expect("copy-account-said", strcmp(test_view.notice, "Copied to Team.") == 0);
	test_view.editing = 0;
	test_frame();
	ce_group_free(group);

	group = test_account_group(TEST_ACCOUNT_SERIES "RRULE:FREQ=MONTHLY\r\n");
	spans = cal_copy_spans(group);
	test_expect("copy-span", spans == 1);
	test_account_show(group, 8, CE_CAN_CHANGE, 1, 0);
	test_press(CAL_ID_COPY_OPEN);
	test_picture("copy-span");
	test_picture_in("ja", "copy-span-ja");
	found = test_find(CAL_ID_COPY_ROW + CAL_LOCAL_MAX, &rect);
	test_expect("copy-span-account", !found);
	found = test_find(CAL_ID_COPY_ROW + home, &rect);
	test_expect("copy-span-local", found);
	test_press(CAL_ID_EDIT_BACK);
	test_view.editing = 0;
	test_frame();
	ce_group_free(group);
}

/* The number of this computer's calendar of a name. */
static unsigned
test_list(
	const char *name)
{
	unsigned lists[CAL_LOCAL_MAX];
	const char *label;
	size_t count;
	size_t at;
	int different;

	count = cal_lists_sorted(lists);
	for (at = 0U; at < count; at++) {
		label = cal_list_label(lists[at]);
		different = strcmp(label, name);
		if (different == 0)
			return lists[at];
	}
	printf("FAIL no calendar %s\n", name);
	test_failures++;
	return 0U;
}

/* Tells whether the store has a folder of a name. */
static int
test_is_folder(
	const char *folder)
{
	char path[1400];
	struct stat status;
	int error;

	(void)snprintf(path, sizeof(path), "%s/%s", test_root, folder);
	error = stat(path, &status);

	return error == 0;
}

/* Presses a place of the copy page and takes the wish it makes. */
static struct cal_wish *
test_copy_press(
	uint32_t id)
{
	test_press(id);

	return test_account_wish();
}
