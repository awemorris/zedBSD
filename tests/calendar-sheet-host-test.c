/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks Calendar's page for the changes that could not be made: the words
 * and choices made of each refused change (trouble.c), from changes built
 * by hand with every reason word, and only the fields that differ as rows;
 * then the band and the page of the view (sheet.c), driven as the window
 * would with items built by hand: each choice of each button, what is asked
 * first, the waiting, the answers, the list changing under the page, a
 * request during an edit or before the first list, the copy of what was
 * meant kept on this computer, and pictures of the page in the languages at
 * the panel's narrowest and widest.  libkeiland's ui.c is
 * included so that the test finds a widget's place.
 *
 *     calendar-sheet-host-test FONT FALLBACK PREFIX
 *
 * The system's zone is Asia/Tokyo and today is 2026-10-05.  With DARK set in
 * the environment the pictures are in the dark appearance.  Writes
 * PREFIX-NAME.ppm pictures, prints "PASS name" or "FAIL name" for each
 * check and ends with "calendar-sheet: PASS" or "calendar-sheet: FAIL (N)".
 */

#include "userland/desktop/libkeiland/ui/ui.c"

#include "userland/desktop/calendar/calendar.h"
#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/calendar/editor.h"
#include "userland/desktop/calendar/feed.h"
#include "userland/desktop/calendar/trouble.h"
#include "userland/desktop/calendar/wish.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The account the changes are of, and another. */
#define TEST_ACCOUNT	"0123456789abcdef0123456789abcdef"
#define TEST_OTHER	"fedcba9876543210fedcba9876543210"

/* The window's size. */
#define TEST_WIDTH	1280
#define TEST_HEIGHT	800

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

/* The pictures' prefix. */
static const char *test_prefix;

/* The checks that failed. */
static int test_failures;

/* A reason word, and what a change of a whole event's title refused with it is. */
static const struct {
	const char *word;
	unsigned kind;
} test_words[] = {
	{ "refused", CAL_TROUBLE_OTHER },
	{ "name", CAL_TROUBLE_OTHER },
	{ "long", CAL_TROUBLE_OTHER },
	{ "large", CAL_TROUBLE_OTHER },
	{ "read_only", CAL_TROUBLE_OTHER },
	{ "gone", CAL_TROUBLE_OTHER },
	{ "source", CAL_TROUBLE_OTHER },
	{ "conflict", CAL_TROUBLE_CHANGED },
	{ "needs", CAL_TROUBLE_SEND },
	{ "returned", CAL_TROUBLE_SEND },
	{ "unknown", CAL_TROUBLE_UNKNOWN },
	{ "unreadable", CAL_TROUBLE_DISCARD },
	{ "damaged", CAL_TROUBLE_DISCARD },
	{ "address", CAL_TROUBLE_OTHER },
	{ "crossing", CAL_TROUBLE_OTHER },
	{ "rule", CAL_TROUBLE_OTHER },
	{ "not_invited", CAL_TROUBLE_OTHER },
	{ "unsafe", CAL_TROUBLE_OTHER },
	{ "stalled", CAL_TROUBLE_OTHER },
	{ "failing", CAL_TROUBLE_OTHER },
	{ "busy", CAL_TROUBLE_OTHER },
	{ "locked", CAL_TROUBLE_OTHER },
	{ "disk", CAL_TROUBLE_OTHER },
	{ "full", CAL_TROUBLE_OTHER },
	{ "sign_in", CAL_TROUBLE_OTHER },
	{ "denied", CAL_TROUBLE_OTHER },
	{ "offline", CAL_TROUBLE_OTHER },
	{ "newer", CAL_TROUBLE_OTHER },
	{ "mount", CAL_TROUBLE_OTHER },
	{ "crowded", CAL_TROUBLE_OTHER },
	{ "service", CAL_TROUBLE_OTHER },
	{ "mystery", CAL_TROUBLE_OTHER }
};

int main(int argc, char **argv);
static void test_expect(const char *name, int good);
static struct ce_group *test_group(const char *title, const char *zone, int hour);
static void test_event_text(char **field, const char *text);
static void test_refused(struct ca_refused *refused, const char *word, struct ce_group *theirs, struct ce_group *mine);
static void test_refused_clear(struct ca_refused *refused);
static const struct cal_trouble_row *test_row(const struct cal_trouble *trouble, const char *label);
static void test_case_words(void);
static void test_case_variants(void);
static void test_case_rows(void);
static void test_case_times(void);
static void test_frame(void);
static int test_find(uint32_t id, struct kl_rect *rect);
static void test_press(uint32_t id);
static void test_key(uint32_t key);
static void test_picture(const char *name);
static void test_item(struct cal_trouble *trouble, unsigned kind, const char *account, uint64_t seq);
static void test_give(const unsigned *kinds, const uint64_t *seqs, size_t count);
static void test_open(unsigned kind, uint64_t seq);
static int test_chosen(unsigned how, int tell, uint64_t seq);
static void test_case_early(void);
static void test_case_choices(void);
static void test_case_answers(void);
static void test_case_list(void);
static void test_case_editing(void);
static void test_case_keep(void);
static void test_case_pictures(void);

/* Runs every case. */
int
main(
	int argc,
	char **argv)
{
	struct cal_date today;
	int error;
	int dark;

	if (argc != 4) {
		fprintf(stderr, "usage: calendar-sheet-host-test FONT FALLBACK PREFIX\n");
		return 2;
	}
	(void)setenv("TZ", "Asia/Tokyo", 1);
	(void)ce_zone_system_again();
	test_prefix = argv[3];

	/* The words and choices, then the rows of the two sides. */
	test_case_words();
	test_case_variants();
	test_case_rows();
	test_case_times();

	/* The view over an empty store. */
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
	dark = getenv("DARK") != NULL;
	if (dark)
		keiui_theme_set(KL_APPEARANCE_DARK, 0);
	today.year = 2026;
	today.month = 10;
	today.day = 5;
	error = cal_view_init(&test_view, &today, test_now);
	if (error != 0)
		return 2;
	test_view.reduce_motion = 1;
	test_frame();

	/* The page of the view. */
	test_case_early();
	test_case_choices();
	test_case_answers();
	test_case_list();
	test_case_editing();
	test_case_keep();
	test_case_pictures();
	cal_view_release(&test_view);

	if (test_failures != 0) {
		printf("calendar-sheet: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendar-sheet: PASS\n");
	return 0;
}

/* The view's log, printed. */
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

/* The appearance asked: dark when DARK is set. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	if (getenv("DARK") != NULL)
		return KL_APPEARANCE_DARK;

	return KL_APPEARANCE_LIGHT;
}

/* Prints a check's result and counts a failure. */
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

/* Makes a one-hour event of 8 October 2026 in a zone, starting at an hour. */
static struct ce_group *
test_group(
	const char *title,
	const char *zone,
	int hour)
{
	struct ce_group *group;
	struct ce_event *event;

	group = ce_group_new();
	if (group == NULL)
		exit(2);
	event = group->master;
	test_event_text(&event->title, title);
	event->start.clock.year = 2026;
	event->start.clock.month = 10;
	event->start.clock.day = 8;
	event->start.clock.hour = hour;
	event->start.zone = ce_zone_named(zone);
	if (event->start.zone == NULL)
		exit(2);
	(void)snprintf(event->start.zone_name, sizeof(event->start.zone_name), "%s", zone);
	event->end = event->start;
	event->end.clock.hour = hour + 1;
	event->marks |= CE_ALARM_NONE;

	/* Succeeded: the caller frees it. */
	return group;
}

/* Sets a text of an event. */
static void
test_event_text(
	char **field,
	const char *text)
{
	int error;

	error = ce_event_text(field, text);
	if (error != 0)
		exit(2);
}

/* Fills a refused change of a whole event's title, refused with a word. */
static void
test_refused(
	struct ca_refused *refused,
	const char *word,
	struct ce_group *theirs,
	struct ce_group *mine)
{
	memset(refused, 0, sizeof(*refused));
	refused->seq = 7U;
	refused->op = CE_OP_CHANGE;
	refused->fields = CE_F_TITLE;
	(void)snprintf(refused->error, sizeof(refused->error), "%s", word);
	refused->title = strdup("Plan");
	refused->calendar = 0U;
	refused->theirs = theirs;
	refused->mine = mine;
}

/* Frees what a refused change holds. */
static void
test_refused_clear(
	struct ca_refused *refused)
{
	free(refused->title);
	free(refused->detail);
	ce_group_free(refused->theirs);
	ce_group_free(refused->mine);
}

/* Finds a row by its label. */
static const struct cal_trouble_row *
test_row(
	const struct cal_trouble *trouble,
	const char *label)
{
	size_t at;
	int order;

	for (at = 0U; at < trouble->row_count; at++) {
		order = strcmp(trouble->rows[at].label, label);
		if (order == 0)
			return &trouble->rows[at];
	}

	return NULL;
}

/* Every reason word of the table, and one it does not know. */
static void
test_case_words(void)
{
	struct ca_refused refused;
	struct cal_trouble trouble;
	char name[64];
	size_t at;
	int error;
	int good;

	for (at = 0U; at < sizeof(test_words) / sizeof(test_words[0]); at++) {
		test_refused(&refused, test_words[at].word, test_group("Theirs", "Asia/Tokyo", 10), test_group("Mine", "Asia/Tokyo", 10));
		error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
		good = error == 0 && trouble.kind == test_words[at].kind && trouble.seq == 7U && trouble.creates == 0;
		if (good)
			good = strcmp(trouble.word, test_words[at].word) == 0 && strcmp(trouble.account, TEST_ACCOUNT) == 0 &&
			       strcmp(trouble.calendar, "Work") == 0 && strcmp(trouble.title, "Plan") == 0 && trouble.reason[0] != '\0';
		(void)snprintf(name, sizeof(name), "T1 the word %s", test_words[at].word);
		test_expect(name, good);
		cal_trouble_clear(&trouble);
		test_refused_clear(&refused);
	}

	/* A word's reason and next step are its own, an unknown one the fallback's. */
	test_refused(&refused, "returned", test_group("Theirs", "Asia/Tokyo", 10), test_group("Mine", "Asia/Tokyo", 10));
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	test_expect("T1 the reason and next step", error == 0 && strcmp(trouble.reason, "This change was made while the account was removed.") == 0 &&
		    strcmp(trouble.next, "Choose whether to send or discard it.") == 0);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);
}

/* The ops, parts and gone events that choose other rows of the table. */
static void
test_case_variants(void)
{
	static const struct {
		const char *name;
		const char *word;
		unsigned op;
		int part;
		int gone;
		unsigned kind;
		int creates;
		int remakes;
	} cases[] = {
		{ "T1 needs cutting a series", "needs", CE_OP_CHANGE, 1, 0, CAL_TROUBLE_SPLIT, 0, 0 },
		{ "T1 needs a creation", "needs", CE_OP_CREATE, 0, 0, CAL_TROUBLE_SEND, 1, 0 },
		{ "T1 needs a turn", "needs", CE_OP_CHANGE_ONE, 0, 0, CAL_TROUBLE_SEND, 0, 0 },
		{ "T1 needs a removal", "needs", CE_OP_DELETE, 0, 0, CAL_TROUBLE_OTHER, 0, 0 },
		{ "T1 gone", "conflict", CE_OP_CHANGE, 0, 1, CAL_TROUBLE_DELETED, 0, 1 },
		{ "T1 a removal of a gone event", "conflict", CE_OP_DELETE, 0, 1, CAL_TROUBLE_DELETED, 0, 0 },
		{ "T1 a removal", "conflict", CE_OP_DELETE, 0, 0, CAL_TROUBLE_REMOVAL, 0, 0 },
		{ "T1 a turn's removal", "conflict", CE_OP_DELETE_ONE, 0, 0, CAL_TROUBLE_REMOVAL, 0, 0 },
		{ "T1 an answer's conflict", "conflict", CE_OP_ANSWER, 0, 0, CAL_TROUBLE_OTHER, 0, 0 },
		{ "T1 a creation's conflict", "conflict", CE_OP_CREATE, 0, 0, CAL_TROUBLE_OTHER, 1, 0 },
		{ "T1 an unknown creation", "unknown", CE_OP_CREATE, 0, 0, CAL_TROUBLE_UNKNOWN, 1, 0 }
	};
	struct ca_refused refused;
	struct cal_trouble trouble;
	size_t at;
	int error;

	for (at = 0U; at < sizeof(cases) / sizeof(cases[0]); at++) {
		test_refused(&refused, cases[at].word, test_group("Theirs", "Asia/Tokyo", 10), test_group("Mine", "Asia/Tokyo", 10));
		refused.op = cases[at].op;
		refused.part = cases[at].part;
		refused.gone = cases[at].gone;
		error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
		test_expect(cases[at].name, error == 0 && trouble.kind == cases[at].kind && trouble.creates == cases[at].creates && trouble.remakes == cases[at].remakes);
		cal_trouble_clear(&trouble);
		test_refused_clear(&refused);
	}

	/* A gone event in a calendar that is gone too cannot be made again. */
	test_refused(&refused, "conflict", NULL, test_group("Mine", "Asia/Tokyo", 10));
	refused.gone = 1;
	refused.calendar = SIZE_MAX;
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "", &trouble);
	test_expect("T1 no calendar to make it in", error == 0 && trouble.kind == CAL_TROUBLE_DELETED && trouble.remakes == 0);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);

	/* The changed turns that making a series again leaves out, and the service's details. */
	test_refused(&refused, "conflict", NULL, test_group("Mine", "Asia/Tokyo", 10));
	refused.gone = 1;
	refused.mine->changes = calloc(2U, sizeof(*refused.mine->changes));
	if (refused.mine->changes == NULL)
		exit(2);
	refused.mine->changes[0] = ce_event_new();
	refused.mine->changes[1] = ce_event_new();
	refused.mine->change_count = 2U;
	refused.detail = strdup("{\"time\":1,\"status\":412,\"code\":\"ErrorIrresolvableConflict\",\"text\":\"Changed.\",\"request\":\"r-1\",\"attempts\":1}");
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	test_expect("T1 lost turns and details", error == 0 && trouble.lost == 2U && trouble.detail != NULL && strstr(trouble.detail, "ErrorIrresolvableConflict") != NULL);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);
}

/* Only the changed fields that differ are rows. */
static void
test_case_rows(void)
{
	struct ca_refused refused;
	struct cal_trouble trouble;
	const struct cal_trouble_row *row;
	int error;

	/* The title differs, the place does not; the notes differ but were not changed. */
	test_refused(&refused, "conflict", test_group("Theirs", "Asia/Tokyo", 10), test_group("Mine", "Asia/Tokyo", 10));
	refused.fields = CE_F_TITLE | CE_F_PLACE;
	test_event_text(&refused.theirs->master->place, "Room");
	test_event_text(&refused.mine->master->place, "Room");
	test_event_text(&refused.theirs->master->notes, "Their notes");
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	row = test_row(&trouble, "Title");
	test_expect("T2 only the title is a row", error == 0 && trouble.kind == CAL_TROUBLE_CHANGED && trouble.row_count == 1U && row != NULL &&
		    strcmp(row->mine, "Mine") == 0 && strcmp(row->theirs, "Theirs") == 0);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);

	/* Every field differing, in the order of the table. */
	test_refused(&refused, "conflict", test_group("Theirs", "Asia/Tokyo", 10), test_group("Mine", "Asia/Tokyo", 14));
	refused.fields = CE_F_TITLE | CE_F_PLACE | CE_F_NOTES | CE_F_WHEN | CE_F_RULE | CE_F_ALARMS;
	test_event_text(&refused.theirs->master->place, "Room");
	test_event_text(&refused.mine->master->place, "Hall");
	test_event_text(&refused.theirs->master->notes, "Old notes");
	test_event_text(&refused.mine->master->notes, "New notes");
	refused.mine->master->marks &= ~CE_ALARM_NONE;
	refused.mine->master->alarms[0] = 10;
	refused.mine->master->alarm_count = 1U;
	refused.mine->rule_count = 1U;
	test_event_text(&refused.mine->rule_text[0], "FREQ=WEEKLY;BYDAY=TH");
	(void)ce_rule_read("FREQ=WEEKLY;BYDAY=TH", &refused.mine->master->start.clock, 0, &refused.mine->rules[0]);
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	test_expect("T2 six rows in order", error == 0 && trouble.row_count == 6U && strcmp(trouble.rows[0].label, "Title") == 0 &&
		    strcmp(trouble.rows[1].label, "When") == 0 && strcmp(trouble.rows[2].label, "Repeat") == 0 && strcmp(trouble.rows[3].label, "Alert") == 0 &&
		    strcmp(trouble.rows[4].label, "Location") == 0 && strcmp(trouble.rows[5].label, "Details") == 0);
	row = test_row(&trouble, "Repeat");
	test_expect("T2 the repeat's words", row != NULL && strcmp(row->mine, "Every week") == 0 && strcmp(row->theirs, "Never") == 0);
	row = test_row(&trouble, "Alert");
	test_expect("T2 the alert's words", row != NULL && strcmp(row->mine, "10 minutes before") == 0 && strcmp(row->theirs, "None") == 0);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);

	/* Nothing the form shows differs: others joined. */
	test_refused(&refused, "conflict", test_group("Same", "Asia/Tokyo", 10), test_group("Same", "Asia/Tokyo", 10));
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	test_expect("T2 nothing differs", error == 0 && trouble.kind == CAL_TROUBLE_JOINED && trouble.row_count == 0U);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);
}

/* The same moment in two zones is no difference; another moment is. */
static void
test_case_times(void)
{
	struct ca_refused refused;
	struct cal_trouble trouble;
	const struct cal_trouble_row *row;
	int error;

	/* 10:00 in Tokyo is 01:00 UTC. */
	test_refused(&refused, "conflict", test_group("Same", "UTC", 1), test_group("Same", "Asia/Tokyo", 10));
	refused.fields = CE_F_WHEN;
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	test_expect("T3 the same moment", error == 0 && trouble.kind == CAL_TROUBLE_JOINED && trouble.row_count == 0U);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);

	/* 10:00 UTC is 19:00 in Tokyo, where the words are shown. */
	test_refused(&refused, "conflict", test_group("Same", "UTC", 10), test_group("Same", "Asia/Tokyo", 10));
	refused.fields = CE_F_WHEN;
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	row = test_row(&trouble, "When");
	test_expect("T3 another moment", error == 0 && trouble.kind == CAL_TROUBLE_CHANGED && row != NULL &&
		    strcmp(row->mine, "Thursday 8 October 2026\n10:00 to 11:00") == 0 && strcmp(row->theirs, "Thursday 8 October 2026\n19:00 to 20:00") == 0);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);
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
	uint32_t key)
{
	test_now += 100000U;
	(void)kl_ui_key(test_ui, key, 1, 0U);
	test_frame();
}

/* Writes the frame as a picture. */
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

/* Fills an item by hand as trouble.c would of a change of that kind. */
static void
test_item(
	struct cal_trouble *trouble,
	unsigned kind,
	const char *account,
	uint64_t seq)
{
	memset(trouble, 0, sizeof(*trouble));
	(void)snprintf(trouble->account, sizeof(trouble->account), "%s", account);
	trouble->seq = seq;
	trouble->kind = kind;
	(void)snprintf(trouble->title, sizeof(trouble->title), "Weekly planning %llu", (unsigned long long)seq);
	(void)snprintf(trouble->calendar, sizeof(trouble->calendar), "Calendar");
	(void)snprintf(trouble->reason, sizeof(trouble->reason), "%s", kl_tr("This change was made while the account was removed."));
	(void)snprintf(trouble->next, sizeof(trouble->next), "%s", kl_tr("Choose whether to send or discard it."));
	if (kind == CAL_TROUBLE_CHANGED) {
		trouble->row_count = 2U;
		trouble->rows[0].label = "Title";
		(void)snprintf(trouble->rows[0].mine, sizeof(trouble->rows[0].mine), "Weekly planning with the whole team of the third floor");
		(void)snprintf(trouble->rows[0].theirs, sizeof(trouble->rows[0].theirs), "Weekly planning");
		trouble->rows[1].label = "Details";
		(void)snprintf(trouble->rows[1].mine, sizeof(trouble->rows[1].mine), "Agenda:\n1. The schedule\n2. The budget\n3. The rooms\n4. Lunch");
		(void)snprintf(trouble->rows[1].theirs, sizeof(trouble->rows[1].theirs), "Agenda to come.");
	}
	if (kind == CAL_TROUBLE_DELETED) {
		trouble->remakes = 1;
		trouble->lost = 2U;
	}
	if (kind == CAL_TROUBLE_REMOVAL) {
		trouble->asks_tell = (int)CAL_TELL_DECLINE;
		trouble->quiet = 1;
	}
	if (kind == CAL_TROUBLE_JOINED) {
		trouble->asks_tell = (int)CAL_TELL_CHANGE;
		trouble->people = 3U;
	}
}

/* Gives the view a list of items of the account, one of each kind and number. */
static void
test_give(
	const unsigned *kinds,
	const uint64_t *seqs,
	size_t count)
{
	struct cal_trouble *troubles;
	size_t at;

	troubles = calloc(count + 1U, sizeof(*troubles));
	if (troubles == NULL)
		exit(2);
	for (at = 0U; at < count; at++)
		test_item(&troubles[at], kinds[at], TEST_ACCOUNT, seqs[at]);
	(void)cal_view_troubles(&test_view, troubles, count);
	test_frame();
}

/* Gives one item and opens the page on it by the band. */
static void
test_open(
	unsigned kind,
	uint64_t seq)
{
	struct kl_rect rect;

	cal_view_settled(&test_view, ENOENT, test_now);
	test_view.sheet.open = 0;
	test_view.sheet.waits = 0;
	test_view.notice[0] = '\0';
	test_give(&kind, &seq, 1U);
	if (!test_find(CAL_ID_SHEET_FIRST, &rect))
		test_press(CAL_ID_SHEET_BAND);
}

/* Whether the window has a choice to hand on, and it is that one. */
static int
test_chosen(
	unsigned how,
	int tell,
	uint64_t seq)
{
	char account[33];
	uint64_t taken_seq;
	unsigned taken_how;
	int taken_tell;
	int taken;

	taken = cal_view_take_settle(&test_view, account, &taken_seq, &taken_how, &taken_tell);
	if (!taken)
		return 0;

	return strcmp(account, TEST_ACCOUNT) == 0 && taken_seq == seq && taken_how == how && taken_tell == tell;
}

/* A request before the first list is kept until it comes, and forgotten after a while. */
static void
test_case_early(
	void)
{
	struct cal_trouble *troubles;
	struct kl_rect rect;

	/* Asked for, then too long without a list. */
	cal_view_troubles_show(&test_view, NULL, test_now);
	test_now += 6000000U;
	test_frame();
	test_expect("T4 a request without a list is forgotten", !test_view.sheet.wanted);

	/* Asked for another account, then the list comes. */
	cal_view_troubles_show(&test_view, TEST_OTHER, test_now);
	troubles = calloc(2U, sizeof(*troubles));
	if (troubles == NULL)
		exit(2);
	test_item(&troubles[0], CAL_TROUBLE_SEND, TEST_ACCOUNT, 1U);
	test_item(&troubles[1], CAL_TROUBLE_SEND, TEST_OTHER, 2U);
	(void)cal_view_troubles(&test_view, troubles, 2U);
	test_frame();
	test_expect("T4 a request before the list opens at the account's first", test_view.sheet.open && test_view.sheet.at == 1U &&
		    test_find(CAL_ID_SHEET_FIRST, &rect));
	test_press(CAL_ID_SHEET_BACK);
	test_expect("T4 Back closes the page, the band stays", !test_view.sheet.open && test_find(CAL_ID_SHEET_BAND, &rect));
}

/* Every button of every kind, what is asked first, and the waiting. */
static void
test_case_choices(
	void)
{
	struct kl_rect rect;

	test_open(CAL_TROUBLE_CHANGED, 10U);
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T4 both changed: the cloud's", test_chosen(CF_SETTLE_DROP, 0, 10U));
	test_expect("T4 waiting, nothing can be pressed", !test_find(CAL_ID_SHEET_FIRST, &rect) && !test_find(CAL_ID_SHEET_SECOND, &rect));
	test_open(CAL_TROUBLE_CHANGED, 10U);
	test_press(CAL_ID_SHEET_SECOND);
	test_expect("T4 both changed: this computer's", test_chosen(CF_SETTLE_MINE, 0, 10U));

	test_open(CAL_TROUBLE_JOINED, 11U);
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T5 others joined: told first", test_view.sheet.question == CAL_SHEET_ASK_TELL && !test_chosen(CF_SETTLE_MINE, 1, 11U));
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T5 others joined: agreed", test_chosen(CF_SETTLE_MINE, 1, 11U));

	test_open(CAL_TROUBLE_JOINED, 11U);
	test_press(CAL_ID_SHEET_SECOND);
	test_expect("T5 discard asks once", test_view.sheet.question == CAL_SHEET_ASK_DISCARD && !test_chosen(CF_SETTLE_DROP, 0, 11U));
	test_press(CAL_ID_SHEET_CANCEL);
	test_expect("T5 discard cancelled", test_view.sheet.question == CAL_SHEET_ASK_NONE && test_find(CAL_ID_SHEET_SECOND, &rect));
	test_press(CAL_ID_SHEET_SECOND);
	test_key(KL_KEY_ESC);
	test_expect("T5 Escape leaves the question", test_view.sheet.open && test_view.sheet.question == CAL_SHEET_ASK_NONE);
	test_press(CAL_ID_SHEET_SECOND);
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T5 discard agreed", test_chosen(CF_SETTLE_DROP, 0, 11U));

	test_open(CAL_TROUBLE_REMOVAL, 12U);
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T5 a removal: the cloud's", test_chosen(CF_SETTLE_DROP, 0, 12U));
	test_open(CAL_TROUBLE_REMOVAL, 12U);
	test_press(CAL_ID_SHEET_SECOND);
	test_press(CAL_ID_SHEET_SECOND);
	test_expect("T5 delete anyway without telling", test_chosen(CF_SETTLE_MINE, 0, 12U));
	test_open(CAL_TROUBLE_REMOVAL, 12U);
	test_press(CAL_ID_SHEET_SECOND);
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T5 delete anyway and tell", test_chosen(CF_SETTLE_MINE, 1, 12U));

	test_open(CAL_TROUBLE_DELETED, 13U);
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T4 gone: made again", test_chosen(CF_SETTLE_REMAKE, 0, 13U));
	test_open(CAL_TROUBLE_DELETED, 13U);
	test_press(CAL_ID_SHEET_SECOND);
	test_expect("T4 gone: left deleted", test_chosen(CF_SETTLE_DROP, 0, 13U));

	test_open(CAL_TROUBLE_SEND, 14U);
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T4 send", test_chosen(CF_SETTLE_AGAIN, 0, 14U));
	test_open(CAL_TROUBLE_OTHER, 15U);
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T4 start over", test_chosen(CF_SETTLE_AGAIN, 0, 15U));
	test_open(CAL_TROUBLE_SPLIT, 16U);
	test_expect("T4 a cut series has only discard", !test_find(CAL_ID_SHEET_SECOND, &rect));
	test_press(CAL_ID_SHEET_FIRST);
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T4 a cut series discarded", test_chosen(CF_SETTLE_DROP, 0, 16U));
	test_open(CAL_TROUBLE_DISCARD, 17U);
	test_expect("T4 what cannot be read has only discard", !test_find(CAL_ID_SHEET_SECOND, &rect));

	/* Tried once, the same change coming back is sent only knowing it may arrive twice. */
	test_open(CAL_TROUBLE_UNKNOWN, 18U);
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T6 try again", test_chosen(CF_SETTLE_AGAIN, 0, 18U));
	cal_view_settled(&test_view, 0, test_now);
	test_frame();
	test_picture("twice");
	test_press(CAL_ID_SHEET_FIRST);
	test_expect("T6 the second time: twice", test_chosen(CF_SETTLE_TWICE, 0, 18U));
	cal_view_settled(&test_view, ENOENT, test_now);
}

/* The answers of the feed. */
static void
test_case_answers(
	void)
{
	static const struct {
		const char *name;
		int error;
		const char *notice;
	} answers[] = {
		{ "T6 not running", ENOTCONN, "Synchronization is not running." },
		{ "T6 being sent", EBUSY, "This change is being sent now." },
		{ "T6 other errors", EIO, "That could not be done. Try again." },
		{ "T6 gone already", ENOENT, "" }
	};
	struct kl_rect rect;
	size_t at;

	for (at = 0U; at < sizeof(answers) / sizeof(answers[0]); at++) {
		test_open(CAL_TROUBLE_SEND, 20U);
		test_press(CAL_ID_SHEET_FIRST);
		(void)test_chosen(CF_SETTLE_AGAIN, 0, 20U);
		test_view.notice[0] = '\0';
		cal_view_settled(&test_view, answers[at].error, test_now);
		test_frame();
		test_expect(answers[at].name, strcmp(test_view.notice, answers[at].notice) == 0 && test_find(CAL_ID_SHEET_FIRST, &rect));
	}

	/* The last one done: the page closes and says so. */
	test_open(CAL_TROUBLE_SEND, 21U);
	test_press(CAL_ID_SHEET_FIRST);
	(void)test_chosen(CF_SETTLE_AGAIN, 0, 21U);
	test_give(NULL, NULL, 0U);
	cal_view_settled(&test_view, 0, test_now);
	test_frame();
	test_expect("T6 all settled", !test_view.sheet.open && strcmp(test_view.notice, "All changes are settled.") == 0 &&
		    !test_find(CAL_ID_SHEET_BAND, &rect));
}

/* The list changing under the page. */
static void
test_case_list(
	void)
{
	static const unsigned kinds[3] = { CAL_TROUBLE_SEND, CAL_TROUBLE_SEND, CAL_TROUBLE_SEND };
	static const uint64_t seqs[3] = { 30U, 31U, 32U };
	static const uint64_t without[2] = { 30U, 32U };
	static const uint64_t moved[2] = { 32U, 30U };
	struct kl_rect rect;

	test_view.sheet.open = 0;
	test_give(kinds, seqs, 3U);
	test_press(CAL_ID_SHEET_BAND);
	test_press(CAL_ID_SHEET_NEXT);
	test_expect("T7 the next one", test_view.sheet.at == 1U);
	test_picture("three");
	test_give(kinds, without, 2U);
	test_expect("T7 the middle one gone shows the one in its place", test_view.sheet.at == 1U && test_view.sheet.troubles[1].seq == 32U);
	test_give(kinds, moved, 2U);
	test_expect("T7 the one shown is followed", test_view.sheet.at == 0U && test_view.sheet.troubles[0].seq == 32U);
	test_press(CAL_ID_SHEET_NEXT);
	test_give(kinds, moved, 1U);
	test_expect("T7 the last gone shows the one before", test_view.sheet.at == 0U && test_view.sheet.open);
	test_expect("T7 one change has no arrows", !test_find(CAL_ID_SHEET_NEXT, &rect));
	test_key(KL_KEY_ESC);
	test_expect("T7 Escape closes the page", !test_view.sheet.open);
}

/* A request during an edit opens the page only after it, with the edit untouched. */
static void
test_case_editing(
	void)
{
	static const unsigned kinds[1] = { CAL_TROUBLE_SEND };
	static const uint64_t seqs[1] = { 40U };
	struct cal_date date;
	struct kl_rect rect;

	test_give(kinds, seqs, 1U);
	date.year = 2026;
	date.month = 10;
	date.day = 8;
	editor_new(&test_view, CAL_WORK, &date);
	test_frame();
	kl_field_set(&test_view.edit_title, "Lunch");
	test_frame();
	cal_view_troubles_show(&test_view, NULL, test_now);
	test_frame();
	test_expect("T8 an edit keeps the panel", test_view.editing && !test_find(CAL_ID_SHEET_FIRST, &rect) && !test_find(CAL_ID_SHEET_BAND, &rect));
	test_expect("T8 the words typed are kept", strcmp(test_view.edit_title.text, "Lunch") == 0);
	test_press(CAL_ID_EDIT_CANCEL);
	test_expect("T8 the page opens after the edit", !test_view.editing && test_view.sheet.open && test_find(CAL_ID_SHEET_FIRST, &rect));
	test_key(KL_KEY_ESC);
}

/* "Keep a Copy": what was meant of a change goes to this computer, and the change stays to be chosen. */
static void
test_case_keep(
	void)
{
	static const unsigned kinds[1] = { CAL_TROUBLE_CHANGED };
	static const uint64_t seqs[1] = { 71U };
	unsigned lists[CAL_LOCAL_MAX];
	struct cal_wish *wish;
	struct kl_rect rect;
	char path[1100];
	size_t count;
	int error;
	int taken;
	int good;

	/* This computer's calendars, in a folder of the test's own. */
	(void)snprintf(path, sizeof(path), "%s-store", test_prefix);
	error = cal_store_open(path);
	if (error != 0)
		exit(2);
	count = cal_lists_sorted(lists);
	test_expect("keep-calendars", count != 0U);
	if (count == 0U)
		return;

	/* A change with nothing meant, or a window that makes no copies, has no button. */
	test_open(CAL_TROUBLE_CHANGED, 70U);
	test_view.copying.offered = 1;
	test_frame();
	test_expect("keep-nothing", !test_find(CAL_ID_COPY_KEEP, &rect));
	test_view.sheet.troubles[0].keeps = 1;
	test_view.copying.offered = 0;
	test_frame();
	test_expect("keep-not-offered", !test_find(CAL_ID_COPY_KEEP, &rect));
	test_view.copying.offered = 1;
	test_frame();
	test_expect("keep-offered", test_find(CAL_ID_COPY_KEEP, &rect));
	test_picture("keep-choices");
	error = kl_tr_open_directory("userland/desktop/locale", "calendar", "ja");
	test_expect("keep-ja", error == 0);
	test_frame();
	test_picture("keep-choices-ja");
	test_press(CAL_ID_COPY_KEEP);
	test_picture("keep-page-ja");
	test_press(CAL_ID_SHEET_BACK);
	kl_tr_close();
	test_frame();

	/* The page lists this computer's calendars alone; Back returns to the change. */
	test_press(CAL_ID_COPY_KEEP);
	test_expect("keep-page", test_find(CAL_ID_COPY_ROW + lists[0], &rect) && test_find(CAL_ID_COPY_NEW, &rect) && !test_find(CAL_ID_COPY_ROW + CAL_LOCAL_MAX, &rect));
	test_picture("keep-page");
	test_press(CAL_ID_SHEET_BACK);
	test_expect("keep-back", test_view.sheet.open && !test_view.copying.sheet && test_find(CAL_ID_SHEET_FIRST, &rect));

	/* Esc leaves the page and keeps the sheet. */
	test_press(CAL_ID_COPY_KEEP);
	test_key(KL_KEY_ESC);
	test_expect("keep-escape", test_view.sheet.open && !test_view.copying.sheet);

	/* A calendar asks for the copy of the change meant. */
	test_press(CAL_ID_COPY_KEEP);
	test_press(CAL_ID_COPY_ROW + lists[0]);
	wish = NULL;
	taken = cal_view_take_wish(&test_view, &wish);
	good = taken && wish != NULL && wish->kind == CAL_WISH_COPY && wish->seq == 70U && wish->folder[0] != '\0' && strcmp(wish->source, TEST_ACCOUNT "/") == 0;
	test_expect("keep-wish", good);
	cal_wish_free(wish);
	cal_view_copied(&test_view, 0, 0U, NULL, test_now);
	test_frame();
	test_expect("keep-done", test_view.sheet.open && !test_view.copying.sheet && test_find(CAL_ID_SHEET_FIRST, &rect));

	/* The page goes when the change under it is another. */
	test_press(CAL_ID_COPY_KEEP);
	test_give(kinds, seqs, 1U);
	test_frame();
	test_expect("keep-changed", !test_view.copying.sheet);
	test_view.copying.offered = 0;
	test_view.sheet.open = 0;
	test_frame();
}

/* The page in each language at the panel's narrowest and widest, and in a window too narrow for the panel. */
static void
test_case_pictures(
	void)
{
	static const char *const languages[6] = { "en", "de", "es", "fr", "ja", "zh" };
	static const char *const labels[] = {
		"Use the Cloud's", "Use This Computer's", "Make It Again", "Leave It Deleted", "Try Again",
		"Send Again Even If It Arrives Twice", "Send", "Start Over", "Discard Change...", "Delete Anyway",
		"Discard", "Cancel", "Continue", "Tell and Delete", "Delete Without Telling", "Delete", "Details", "Copy", "Back"
	};
	static const unsigned kinds[3] = { CAL_TROUBLE_CHANGED, CAL_TROUBLE_DELETED, CAL_TROUBLE_REMOVAL };
	static const uint64_t seqs[3] = { 50U, 51U, 52U };
	static const int widths[2] = { 280, 460 };
	const char *words;
	char name[64];
	size_t language;
	size_t label;
	size_t first;
	int room;
	int width;
	int fits;
	int error;
	int i;

	for (language = 0U; language < 6U; language++) {
		if (language != 0U) {
			error = kl_tr_open_directory("userland/desktop/locale", "calendar", languages[language]);
			(void)snprintf(name, sizeof(name), "T7 the %s words", languages[language]);
			test_expect(name, error == 0);
		}

		/* Every button's words fit the narrowest page, on one line or two. */
		fits = 1;
		room = 280 - 28 - 8 - 16;
		for (label = 0U; label < sizeof(labels) / sizeof(labels[0]); label++) {
			words = kl_tr(labels[label]);
			first = kl_text_break(&test_text, words, 13U, 1, room);
			while (words[first] == ' ')
				first++;
			if (kl_text_width(&test_text, words + first, strlen(words + first), 13U, 1) > room) {
				printf("wide: %s\n", words);
				fits = 0;
			}
		}
		(void)snprintf(name, sizeof(name), "T7 the %s buttons fit", languages[language]);
		test_expect(name, fits);

		for (i = 0; i < 2; i++) {
			width = widths[i];
			test_view.panes.panes[CAL_PANE_PANEL].chosen = width;
			test_view.sheet.open = 0;
			test_give(kinds, seqs, 3U);
			(void)snprintf(name, sizeof(name), "%s-%d-band", languages[language], width);
			test_picture(name);
			test_press(CAL_ID_SHEET_BAND);
			(void)snprintf(name, sizeof(name), "%s-%d-changed", languages[language], width);
			test_picture(name);
			test_press(CAL_ID_SHEET_NEXT);
			(void)snprintf(name, sizeof(name), "%s-%d-deleted", languages[language], width);
			test_picture(name);
			test_press(CAL_ID_SHEET_NEXT);
			test_press(CAL_ID_SHEET_SECOND);
			(void)snprintf(name, sizeof(name), "%s-%d-tell", languages[language], width);
			test_picture(name);
			test_press(CAL_ID_SHEET_CANCEL);
			test_press(CAL_ID_SHEET_PREVIOUS);
			test_press(CAL_ID_SHEET_PREVIOUS);
		}
		if (language != 0U)
			kl_tr_close();
	}

	/* The details opened and copied. */
	test_view.panes.panes[CAL_PANE_PANEL].chosen = 300;
	test_view.sheet.open = 0;
	test_give(kinds, seqs, 1U);
	test_view.sheet.troubles[0].detail = strdup("Time: 2026-10-05 09:00\nStatus: 412\nCode: ErrorIrresolvableConflict\nThe item was changed.\nRequest: 9d1f-22");
	test_press(CAL_ID_SHEET_BAND);
	test_press(CAL_ID_SHEET_DETAILS);
	test_picture("details");
	{
		char *copied;
		int taken;

		copied = NULL;
		test_press(CAL_ID_SHEET_COPY);
		taken = cal_view_take_copy(&test_view, &copied);
		test_expect("T6 Copy gives the details", taken == 1 && copied != NULL && strcmp(copied, test_view.sheet.troubles[0].detail) == 0);
		free(copied);
	}

	/* A window too narrow for the panel: over the months. */
	test_width = 900;
	test_height = 600;
	test_frame();
	test_picture("narrow");
	test_expect("T7 over the months", test_view.sheet.open);
	test_width = TEST_WIDTH;
	test_height = TEST_HEIGHT;
	test_key(KL_KEY_ESC);
}
