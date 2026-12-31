/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window of the browser's history and bookmarks (library-view.c,
 * library-side.c): draws it with libkeiland's widgets and text, works it with
 * keys, the pointer and a finger, and writes pictures in the light and the
 * dark appearance at three scales.  The words and places of each frame are read through
 * kl_text_draw_fit and kl_text_draw (the buttons'), and the rows drawn
 * counted through kl_list_row.
 *
 *   browser-library-view-host-test OUTDIR FONT FALLBACK [speed]
 *
 * Runs in the zone of Tokyo, from the top of the tree (for the Japanese).
 */

#include "shell/library-view.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define KEY_ESC_CODE	1U
#define KEY_ENTER_CODE	28U
#define KEY_T		20U
#define KEY_C		46U
#define KEY_A		30U
#define KEY_Q		16U
#define KEY_DOWN_CODE	108U
#define KEY_DELETE_CODE	111U
#define KEY_D		32U
#define KEY_M		50U
#define KEY_N		49U
#define KEY_O		24U
#define KEY_BACKSPACE_CODE	14U
#define KEY_F2_CODE	60U
#define KEY_UP_CODE	103U

/* A point in the right panel of a window 900 wide, past the left panel. */
#define MAIN_X		420

/* The moment of the sample, 2026-12-30 15:00 in Tokyo, and its visits. */
#define NOW_MS		1798610400000LL
#define AT_1402		1798606920000LL
#define AT_1430		1798608600000LL
#define AT_1300		1798603200000LL
#define AT_YESTERDAY	1798502400000LL
#define AT_DECEMBER	1796086800000LL
#define AT_LAST_YEAR	1762299000000LL

/* A text a frame drew. */
struct drawn {
	char text[256];
	int x;
	int width;
	int baseline;
};

unsigned kl_appearance_get(const struct kl_appearance *appearance);
void keiui_theme_set(unsigned appearance, unsigned accent);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
unsigned __real_kl_list_row(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, struct kl_list *list, size_t index, struct kl_rect *row, kl_color *ink);
unsigned __wrap_kl_list_row(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, struct kl_list *list, size_t index, struct kl_rect *row, kl_color *ink);

static struct kl_text text;
static struct kl_ui *ui;
static struct kl_canvas canvas;
static struct kl_style style;
static struct library_view view;
static struct bookmark_list marks;
static uint32_t pixels[1440 * 960];
static struct drawn drawn[512];
static unsigned drawn_count;
static unsigned rows_drawn;
static unsigned appearance_now = KL_APPEARANCE_LIGHT;
static unsigned scale_now = 96U;
static const char *out_dir;
static int failures;
static int width = 900;
static int height = 620;
static uint64_t now_us = 1000000U;
static struct library_act chosen;
static char chosen_url[256];
static char chosen_host[256];
static char chosen_title[512];
static unsigned changes_asked;

static void record(const char *string, size_t length, int x, int baseline, int width);
static void check(int ok, const char *what);
static void draw(void);
static void keep(const struct library_act *act);
static void frames(void);
static void press(uint32_t key, unsigned modifiers);
static void click(int x, int y);
static void click_again(int x, int y);
static void tap(int x, int y);
static int row_y(int row);
static const struct drawn *find(const char *words);
static void add(struct history_list *list, int64_t when_ms, const char *url, const char *title);
static void take_sample(void);
static void view_start(void);
static void test_rows(void);
static void test_widths(void);
static void test_words(void);
static void test_search(void);
static void test_open(void);
static void test_japanese(void);
static void take_after(const char *without);
static void test_remove(void);
static void test_menu(void);
static void click_words(const char *words);
static void test_clear(void);
static void test_pictures(void);
static void test_speed(void);
static const struct drawn *find_main(const char *words);
static uint32_t mark(uint32_t parent, const char *url, const char *title);
static void marks_start(void);
static void test_bookmarks(void);
static void sheet_key(uint32_t id, uint32_t key, unsigned modifiers);
static void select_row(int row);
static void test_edit(void);
static void test_new_folder(void);
static int side_y(int row);
static uint32_t id_of_folder(const char *title);
static void apply_answer(void);
static void test_delete(void);
static void test_move(void);
static void test_side_menu(void);
static void test_file_menu(void);
static void write_picture(const char *name, int pixel_width, int pixel_height);

/* The appearance the test says the desktop has. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return appearance_now;
}

/* Keeps each text the view draws. */
int
__wrap_kl_text_draw_fit(
	struct kl_text *font,
	struct kl_canvas *target,
	int x,
	int baseline,
	const char *string,
	unsigned size,
	int bold,
	int room,
	kl_color color)
{
	int result;

	record(string, strlen(string), x, baseline, room);
	result = __real_kl_text_draw_fit(font, target, x, baseline, string, size, bold, room, color);
	return result;
}

/* Keeps each text a button draws. */
int
__wrap_kl_text_draw(
	struct kl_text *font,
	struct kl_canvas *target,
	int x,
	int baseline,
	const char *string,
	size_t length,
	unsigned size,
	int bold,
	kl_color color)
{
	int result;

	record(string, length, x, baseline, 0);
	result = __real_kl_text_draw(font, target, x, baseline, string, length, size, bold, color);
	return result;
}

/* Keeps one text of the frame. */
static void
record(
	const char *string,
	size_t length,
	int x,
	int baseline,
	int room)
{
	if (drawn_count >= 512U)
		return;
	(void)snprintf(drawn[drawn_count].text, sizeof(drawn[0].text), "%.*s", (int)length, string);
	drawn[drawn_count].x = x;
	drawn[drawn_count].width = room;
	drawn[drawn_count].baseline = baseline;
	drawn_count++;
}

/* Counts the rows drawn. */
unsigned
__wrap_kl_list_row(
	struct kl_ui *input,
	const struct kl_style *look,
	uint32_t id,
	const struct kl_rect *rect,
	struct kl_list *list,
	size_t index,
	struct kl_rect *row,
	kl_color *ink)
{
	unsigned result;

	rows_drawn++;
	result = __real_kl_list_row(input, look, id, rect, list, index, row, ink);
	return result;
}

/* Records a check's outcome and says it. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok   %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	failures++;
}

/* Draws one frame. */
static void
draw(void)
{
	struct library_act act;
	int pixel_width;
	int pixel_height;

	pixel_width = width * (int)scale_now / 96;
	pixel_height = height * (int)scale_now / 96;
	kl_canvas_release(&canvas);
	assert(kl_canvas_init(&canvas, pixels, (size_t)pixel_width, pixel_width, pixel_height) == 0);
	kl_canvas_set_scale(&canvas, scale_now);
	style.canvas = &canvas;
	drawn_count = 0U;
	rows_drawn = 0U;
	now_us += 20000U;
	library_view_draw(&view, ui, &style, width, height, now_us, &act);
	if (act.kind != LIBRARY_ACT_NONE)
		keep(&act);
}

/* Keeps what a frame or a menu chose, with copies of its words. */
static void
keep(
	const struct library_act *act)
{
	const char *url;
	const char *host;

	chosen = *act;
	url = act->url;
	host = NULL;
	if (act->kind == LIBRARY_ACT_ERASE) {
		url = act->erase.url;
		host = act->erase.host;
	}
	chosen_url[0] = '\0';
	if (url != NULL)
		(void)snprintf(chosen_url, sizeof(chosen_url), "%s", url);
	chosen_host[0] = '\0';
	if (host != NULL)
		(void)snprintf(chosen_host, sizeof(chosen_host), "%s", host);
	chosen_title[0] = '\0';
	if (act->kind == LIBRARY_ACT_CHANGE) {
		changes_asked++;
		if (act->change.url != NULL)
			(void)snprintf(chosen_url, sizeof(chosen_url), "%s", act->change.url);
		if (act->change.title != NULL)
			(void)snprintf(chosen_title, sizeof(chosen_title), "%s", act->change.title);
	}
}

/* Draws as the window would: the keys nothing took go to the view, until nothing is left to show. */
static void
frames(void)
{
	struct kl_event event;
	int turn;

	for (turn = 0; turn < 6; turn++) {
		draw();
		while (kl_ui_take(ui, &event) != 0)
			(void)library_view_key(&view, &event);
		if (!view.redraw && !view.moving)
			break;
	}
}

/* Presses a key and draws the frames that answer it; the choice is left in chosen. */
static void
press(
	uint32_t key,
	unsigned modifiers)
{
	memset(&chosen, 0, sizeof(chosen));
	(void)kl_ui_key(ui, key, 1, modifiers);
	(void)kl_ui_key(ui, key, 0, modifiers);
	frames();
}

/* Clicks a point. */
static void
click(
	int x,
	int y)
{
	memset(&chosen, 0, sizeof(chosen));
	now_us += 1000000U;
	(void)kl_ui_pointer_motion(ui, x, y);
	(void)kl_ui_pointer_button(ui, 1, now_us);
	(void)kl_ui_pointer_button(ui, 0, now_us);
	frames();
}

/* Clicks the same point again soon enough to make a double click. */
static void
click_again(
	int x,
	int y)
{
	memset(&chosen, 0, sizeof(chosen));
	now_us += 50000U;
	(void)kl_ui_pointer_motion(ui, x, y);
	(void)kl_ui_pointer_button(ui, 1, now_us);
	(void)kl_ui_pointer_button(ui, 0, now_us);
	frames();
}

/* Taps a point with a finger. */
static void
tap(
	int x,
	int y)
{
	memset(&chosen, 0, sizeof(chosen));
	now_us += 1000000U;
	(void)kl_ui_touch_down(ui, 1, now_us, now_us, x, y);
	(void)kl_ui_touch_up(ui, 1, now_us + 50000U, now_us + 50000U);
	now_us += 50000U;
	frames();
}

/* The middle of a row, with the list at its top. */
static int
row_y(
	int row)
{
	return 8 + 12 + style.theme->control_height + 8 + style.theme->row_height * row + style.theme->row_height / 2;
}

/* The text drawn with these words in the last frame, or NULL. */
static const struct drawn *
find(
	const char *words)
{
	unsigned index;

	for (index = 0U; index < drawn_count; index++) {
		if (strcmp(drawn[index].text, words) == 0)
			return &drawn[index];
	}
	return NULL;
}

/* Puts one visit at the end of a list built by the test. */
static void
add(
	struct history_list *list,
	int64_t when_ms,
	const char *url,
	const char *title)
{
	if (list->count == list->room) {
		list->room = list->room * 2U + 16U;
		list->visits = realloc(list->visits, list->room * sizeof(*list->visits));
		assert(list->visits != NULL);
	}
	list->visits[list->count].when_ms = when_ms;
	list->visits[list->count].url = strdup(url);
	list->visits[list->count].title = strdup(title);
	list->count++;
}

/* The sample: two pages today, one yesterday, one this December, one last year. */
static void
take_sample(void)
{
	struct history_list list;

	memset(&list, 0, sizeof(list));
	add(&list, AT_LAST_YEAR, "https://old.example/", "Old");
	add(&list, AT_DECEMBER, "https://dec.example/", "December");
	add(&list, AT_YESTERDAY, "https://y.example/", "Yesterday's page");
	add(&list, AT_1300, "https://site.test/notes", "");
	add(&list, AT_1402, "https://example.org/cats", "Cats");
	library_view_take(&view, &list, 0, NOW_MS);
	check(list.visits == NULL && list.count == 0U, "the view keeps the visits given");
}

/* Starts a view with a fresh input. */
static void
view_start(void)
{
	if (ui != NULL) {
		kl_ui_destroy(ui);
		library_view_release(&view);
	}
	ui = kl_ui_create();
	assert(ui != NULL);
	assert(library_view_init(&view) == 0);
	frames();
}

/* Cases 1, 2 and 9's beginning: the headings, the rows and their parts. */
static void
test_rows(void)
{
	const struct drawn *today;
	const struct drawn *host;
	const struct drawn *title;

	view_start();
	take_sample();
	frames();
	today = find("Today");
	check(today != NULL && find("Yesterday") != NULL, "1 today and yesterday");
	check(find("Dec 1") != NULL, "1 a day of this year by month and day");
	check(find("Nov 5, 2025") != NULL, "1 a day of another year with the year");
	check(find("2") != NULL, "1 the number of pages at the heading's right");
	check(find("14:02") != NULL && find("13:00") != NULL, "the times");
	check(find("Cats") != NULL, "the titles");
	check(find("https://site.test/notes") != NULL, "2 a page without a title shows its URL");
	host = find("example.org");
	title = find("Cats");
	check(host != NULL && title != NULL && title->x + title->width <= host->x, "the title stops before the host");
}

/* Cases 3 and 4: a narrow window has no host, and long words are cut. */
static void
test_widths(void)
{
	struct history_list list;
	const struct drawn *host;
	const struct drawn *title;
	int inner;

	view_start();
	take_sample();
	width = 400;
	frames();
	check(find("Cats") != NULL && find("example.org") == NULL, "3 no host in a panel narrower than 420");
	width = 900;
	frames();

	view_start();
	memset(&list, 0, sizeof(list));
	add(&list, AT_1402, "https://a-very-long-host-name-that-goes-on-and-on-without-end-and-then-some-more-of-it.example.org/",
	    "A title that is so long that it cannot ever fit inside of the row it is drawn in, not even by half, and it goes on");
	library_view_take(&view, &list, 0, NOW_MS);
	frames();
	inner = width - 16 - 200 - 24;
	host = find("a-very-long-host-name-that-goes-on-and-on-without-end-and-then-some-more-of-it.example.org");
	title = find("A title that is so long that it cannot ever fit inside of the row it is drawn in, not even by half, and it goes on");
	check(host != NULL && host->width <= inner * 30 / 100, "4 a long host takes at most 30 %");
	check(title != NULL && host != NULL && title->x + title->width <= host->x && host->x + host->width <= width - 8, "4 a long title is cut before the host, inside the panel");
}

/* Cases 5 to 8: the word in place of the list. */
static void
test_words(void)
{
	struct history_list list;

	view_start();
	view.loading = 1;
	frames();
	check(find("Loading...") != NULL && rows_drawn == 0U, "5 Loading... while reading");
	view.loading = 0;
	frames();
	check(find("No pages yet") != NULL, "6 no history");
	take_sample();
	frames();
	press(KEY_Q, 0U);
	press(KEY_Q, 0U);
	check(find("Nothing found") != NULL && rows_drawn == 0U, "7 a search with nothing");
	view_start();
	memset(&list, 0, sizeof(list));
	library_view_take(&view, &list, EACCES, NOW_MS);
	frames();
	check(find("History cannot be read.") != NULL, "8 a history that cannot be read");
}

/* Cases 9 to 11: typing, Enter, the down arrow and Esc. */
static void
test_search(void)
{
	long selected;

	view_start();
	take_sample();
	frames();
	click(MAIN_X, row_y(1));
	check(view.list.selected == 1 && !view.typing, "a click on a row selects it");
	click(MAIN_X, 8 + 12 + style.theme->control_height / 2);
	check(view.typing, "a click on the search gives it the keyboard");
	view.list.scroll.y = 30.0;
	press(KEY_C, 0U);
	press(KEY_A, 0U);
	press(KEY_T, 0U);
	check(strcmp(view.search.text, "cat") == 0 && view.rows.count == 2U, "9 typing builds the rows again");
	check(view.list.selected == -1 && view.list.scroll.y == 0.0, "9 from the top with nothing selected");

	press(KEY_ENTER_CODE, 0U);
	check(view.list.selected == 1 && !view.typing && chosen.kind == LIBRARY_ACT_NONE, "10 Enter in the search moves to the first page");

	click(MAIN_X, 8 + 12 + style.theme->control_height / 2);
	press(KEY_DOWN_CODE, 0U);
	selected = view.list.selected;
	check(selected == 1 && !view.typing, "10 the down arrow moves to the first page");
	press(KEY_DOWN_CODE, 0U);
	check(view.list.selected == 1 && view.rows.count == 2U, "the list takes the arrows itself");

	click(MAIN_X, 8 + 12 + style.theme->control_height / 2);
	press(KEY_ESC_CODE, 0U);
	check(view.search.length == 0U && view.rows.count == 9U, "11 Esc takes the words out");
	press(KEY_ESC_CODE, 0U);
	check(view.search.length == 0U && view.rows.count == 9U && view.typing, "11 Esc with no words does nothing");
}

/* Cases 12, 13 and the selection kept across a load. */
static void
test_open(void)
{
	struct history_list list;
	long at;

	view_start();
	take_sample();
	frames();

	click(MAIN_X, row_y(1));
	check(chosen.kind == LIBRARY_ACT_NONE, "12 one click only selects");
	click_again(MAIN_X, row_y(1));
	check(chosen.kind == LIBRARY_ACT_OPEN && strcmp(chosen_url, "https://example.org/cats") == 0, "12 a double click opens");
	view.control = 1;
	click(MAIN_X, row_y(1));
	click_again(MAIN_X, row_y(1));
	check(chosen.kind == LIBRARY_ACT_OPEN_BEHIND, "12 with Control held it opens behind");
	view.control = 0;

	click(MAIN_X, row_y(2));
	press(KEY_ENTER_CODE, 0U);
	check(chosen.kind == LIBRARY_ACT_OPEN && strcmp(chosen_url, "https://site.test/notes") == 0, "12 Enter opens");
	press(KEY_ENTER_CODE, KL_MOD_CTRL);
	check(chosen.kind == LIBRARY_ACT_OPEN_BEHIND && strcmp(chosen_url, "https://site.test/notes") == 0, "12 Control with Enter opens behind");

	tap(MAIN_X, row_y(1));
	check(chosen.kind == LIBRARY_ACT_OPEN && strcmp(chosen_url, "https://example.org/cats") == 0, "12 a finger's tap opens");

	click(MAIN_X, row_y(0));
	press(KEY_ENTER_CODE, 0U);
	check(chosen.kind == LIBRARY_ACT_NONE, "13 Enter on a heading does nothing");
	click(MAIN_X, row_y(0));
	click_again(MAIN_X, row_y(0));
	check(chosen.kind == LIBRARY_ACT_NONE, "13 a double click on a heading does nothing");
	tap(MAIN_X, row_y(0));
	check(chosen.kind == LIBRARY_ACT_NONE, "13 a tap on a heading does nothing");

	/* The selected page stays selected when the history is read again with a newer visit. */
	click(MAIN_X, row_y(2));
	at = view.list.selected;
	check(at == 2, "the Notes row selected");
	memset(&list, 0, sizeof(list));
	add(&list, AT_YESTERDAY, "https://y.example/", "Yesterday's page");
	add(&list, AT_1300, "https://site.test/notes", "");
	add(&list, AT_1402, "https://example.org/cats", "Cats");
	add(&list, AT_1430, "https://new.example/", "New");
	library_view_take(&view, &list, 0, NOW_MS);
	frames();
	check(view.list.selected == 3, "the selection follows its page");

	/* The row under a point, for the middle button. */
	check(library_view_row_at(&view, &style, width, height, MAIN_X, row_y(3)) == 3, "the row under a point");
	check(library_view_row_at(&view, &style, width, height, 2, row_y(3)) == -1 && library_view_row_at(&view, &style, width, height, MAIN_X, 10) == -1, "no row outside the list");
}

/* The same words in Japanese. */
static void
test_japanese(void)
{
	int error;

	error = kl_tr_open_directory("userland/desktop/locale", "browser", "ja");
	check(error == 0, "the Japanese catalog opens");
	view_start();
	take_sample();
	frames();
	check(find("今日") != NULL && find("昨日") != NULL, "today and yesterday in Japanese");
	check(find("12月1日") != NULL && find("2025年11月5日") != NULL, "the dates in Japanese");
}

/* The sample's visits without one URL (or without today's, for NULL "today"), taken as the read after an erase. */
static void
take_after(
	const char *without)
{
	static const struct {
		long long when_ms;
		const char *url;
		const char *title;
	} sample[] = {
		{ AT_LAST_YEAR, "https://old.example/", "Old" },
		{ AT_DECEMBER, "https://dec.example/", "December" },
		{ AT_YESTERDAY, "https://y.example/", "Yesterday's page" },
		{ AT_1300, "https://site.test/notes", "" },
		{ AT_1402, "https://example.org/cats", "Cats" }
	};
	struct history_list list;
	unsigned index;

	memset(&list, 0, sizeof(list));
	for (index = 0U; index < 5U; index++) {
		if (strcmp(sample[index].url, without) == 0)
			continue;
		if (strcmp(without, "today") == 0 && sample[index].when_ms >= AT_1300)
			continue;
		add(&list, sample[index].when_ms, sample[index].url, sample[index].title);
	}
	library_view_erased(&view, 0);
	library_view_take(&view, &list, 0, NOW_MS);
	frames();
}

/* Removing visits with the Delete key: a page, a day, the wait, a failure and the row selected after. */
static void
test_remove(void)
{
	struct history_list list;
	int64_t from;
	int64_t to;
	char url[64];
	double scrolled;
	int i;

	library_day(NOW_MS, &from, &to);
	view_start();
	take_sample();
	frames();
	click(MAIN_X, row_y(1));
	press(KEY_DELETE_CODE, 0U);
	check(chosen.kind == LIBRARY_ACT_ERASE && strcmp(chosen_url, "https://example.org/cats") == 0 && chosen_host[0] == '\0', "r1 Delete asks to remove the page");
	check(chosen.erase.from_ms == from && chosen.erase.to_ms == to, "r1 on that day alone");
	press(KEY_DELETE_CODE, 0U);
	check(view.busy && chosen.kind == LIBRARY_ACT_NONE, "r10 nothing is removed while one removal runs");
	take_after("https://example.org/cats");
	check(!view.busy && view.list.selected == 1 && view.rows.count == 8U, "r8 the row at the same place is selected after");
	check(strcmp(view.visits.visits[view.rows.rows[1].visit].url, "https://site.test/notes") == 0, "r8 which is the next page");

	view_start();
	take_sample();
	frames();
	click(MAIN_X, row_y(0));
	press(KEY_DELETE_CODE, 0U);
	check(chosen.kind == LIBRARY_ACT_ERASE && chosen_url[0] == '\0' && chosen_host[0] == '\0', "r2 Delete on a heading asks to remove the day");
	check(chosen.erase.from_ms == from && chosen.erase.to_ms == to, "r2 the whole of that day");
	take_after("today");
	check(view.list.selected == 1 && !view.rows.rows[1].heading, "r8 after a day, the page below the heading at its place");

	view_start();
	take_sample();
	frames();
	click(MAIN_X, row_y(8));
	press(KEY_DELETE_CODE, 0U);
	take_after("https://old.example/");
	check(view.rows.count == 7U && view.list.selected == 6, "r8 after the last row, the new last row");

	view_start();
	take_sample();
	frames();
	click(MAIN_X, row_y(1));
	press(KEY_DELETE_CODE, 0U);
	library_view_erased(&view, EIO);
	frames();
	check(!view.busy && view.list.selected == 1 && find("The history could not be changed.") != NULL, "r9 a failed removal is said");
	check(find("Cats") != NULL, "r9 and nothing is taken from the list");
	library_view_quiet(&view);
	frames();
	check(find("The history could not be changed.") == NULL, "r9 the next action takes the word away");

	click(MAIN_X, 8 + 12 + style.theme->control_height / 2);
	press(KEY_C, 0U);
	view.list.selected = 1;
	press(KEY_DELETE_CODE, 0U);
	check(view.typing && chosen.kind == LIBRARY_ACT_NONE, "r1 Delete in the search is the field's");

	view_start();
	memset(&list, 0, sizeof(list));
	for (i = 0; i < 100; i++) {
		(void)snprintf(url, sizeof(url), "https://example.org/%d", i);
		add(&list, AT_1402 - (long long)i * 1000LL, url, "A page");
	}
	library_view_take(&view, &list, 0, NOW_MS);
	frames();
	view.list.scroll.y = 400.0;
	view.list.selected = 20;
	scrolled = view.list.scroll.y;
	memset(&list, 0, sizeof(list));
	for (i = 1; i < 100; i++) {
		(void)snprintf(url, sizeof(url), "https://example.org/%d", i);
		add(&list, AT_1402 - (long long)i * 1000LL, url, "A page");
	}
	library_view_erased(&view, 0);
	library_view_take(&view, &list, 0, NOW_MS);
	frames();
	check(view.list.scroll.y == scrolled, "r8 the scroll is kept");
}

/* The rows' menu: its rows, what each asks, and the right button and a long press on a row. */
static void
test_menu(void)
{
	struct kl_menu_entry rows[LIBRARY_MENU_ROWS];
	struct library_act act;
	const char *host;
	struct history_list list;
	size_t count;
	size_t length;

	view_start();
	take_sample();
	frames();
	click(MAIN_X, row_y(1));
	length = library_view_site(&view, &host);
	check(length == strlen("example.org") && strncmp(host, "example.org", length) == 0, "r3 the host of the row chosen");
	count = library_view_menu_rows(&view, rows, LIBRARY_MENU_ROWS);
	check(count == 6U && strcmp(rows[0].label, "Open") == 0 && strcmp(rows[1].label, "Open in New Tab") == 0 &&
	    strcmp(rows[2].label, "Copy Link") == 0 && rows[3].type == KL_MENU_ITEM_SEPARATOR &&
	    strcmp(rows[4].label, "Remove") == 0 && strcmp(rows[5].label, "Remove All from example.org") == 0, "r4 the menu of a page");
	check(rows[0].action == LIBRARY_MENU_OPEN && rows[1].action == LIBRARY_MENU_OPEN_BEHIND && rows[2].action == LIBRARY_MENU_COPY &&
	    rows[4].action == LIBRARY_MENU_REMOVE && rows[5].action == LIBRARY_MENU_REMOVE_SITE, "r4 each row asks its own");

	library_view_menu(&view, LIBRARY_MENU_OPEN, &act);
	check(act.kind == LIBRARY_ACT_OPEN && strcmp(act.url, "https://example.org/cats") == 0, "r4 Open");
	library_view_menu(&view, LIBRARY_MENU_OPEN_BEHIND, &act);
	check(act.kind == LIBRARY_ACT_OPEN_BEHIND, "r4 Open in New Tab");
	library_view_menu(&view, LIBRARY_MENU_COPY, &act);
	check(act.kind == LIBRARY_ACT_COPY && strcmp(act.url, "https://example.org/cats") == 0, "r4 Copy Link");
	library_view_menu(&view, LIBRARY_MENU_REMOVE_SITE, &act);
	keep(&act);
	check(chosen.kind == LIBRARY_ACT_ERASE && strcmp(chosen_host, "example.org") == 0 && chosen_url[0] == '\0' &&
	    chosen.erase.from_ms == INT64_MIN && chosen.erase.to_ms == INT64_MAX, "r3 Remove All from the host, of every day");
	library_view_menu(&view, LIBRARY_MENU_REMOVE, &act);
	check(act.kind == LIBRARY_ACT_NONE, "r10 nothing more while the removal runs");
	library_view_erased(&view, EIO);
	library_view_menu(&view, LIBRARY_MENU_REMOVE, &act);
	keep(&act);
	check(chosen.kind == LIBRARY_ACT_ERASE && strcmp(chosen_url, "https://example.org/cats") == 0, "r1 the menu's Remove");
	library_view_erased(&view, EIO);

	click(MAIN_X, row_y(0));
	count = library_view_menu_rows(&view, rows, LIBRARY_MENU_ROWS);
	check(count == 1U && strcmp(rows[0].label, "Remove") == 0 && rows[0].action == LIBRARY_MENU_REMOVE, "r4 a heading's menu removes alone");

	view_start();
	memset(&list, 0, sizeof(list));
	add(&list, AT_1402, "file:///home/a/notes.html", "Notes");
	library_view_take(&view, &list, 0, NOW_MS);
	frames();
	click(MAIN_X, row_y(1));
	count = library_view_menu_rows(&view, rows, LIBRARY_MENU_ROWS);
	check(count == 5U && strcmp(rows[4].label, "Remove") == 0, "r3 a file has no host to remove");

	view_start();
	take_sample();
	frames();
	memset(&chosen, 0, sizeof(chosen));
	library_view_context(&view, MAIN_X, row_y(2));
	frames();
	check(chosen.kind == LIBRARY_ACT_MENU && view.list.selected == 2 && chosen.x == MAIN_X && chosen.y == row_y(2), "r12 the right button chooses the row and asks its menu");

	memset(&chosen, 0, sizeof(chosen));
	now_us += 1000000U;
	(void)kl_ui_touch_down(ui, 1, now_us, now_us, MAIN_X, row_y(1));
	frames();
	now_us += 700000U;
	frames();
	(void)kl_ui_touch_up(ui, 1, now_us, now_us);
	frames();
	check(chosen.kind == LIBRARY_ACT_MENU && view.list.selected == 1, "r12 a long press does too, and opens nothing");
}

/* Clicks the words drawn in the last frame, if they are there. */
static void
click_words(
	const char *words)
{
	const struct drawn *found;

	found = find(words);
	check(found != NULL, words);
	if (found == NULL)
		return;
	click(found->x + 4, found->baseline - 4);
}

/* "Clear History...": the card, its times, what keeps them from the rows behind, and the empty history. */
static void
test_clear(void)
{
	static const char *const spans[] = { "Last hour", "Today", "Last 7 days", "All time" };
	struct history_list list;
	int64_t today;
	int64_t unused;
	int64_t from[4];
	int inside;
	unsigned index;
	unsigned item;
	const struct drawn *body;

	library_day(NOW_MS, &today, &unused);
	from[0] = NOW_MS - 3600000LL;
	from[1] = today;
	from[2] = NOW_MS - 7LL * 86400000LL;
	from[3] = INT64_MIN;

	view_start();
	take_sample();
	frames();
	click(MAIN_X, row_y(1));
	click_words("Clear History...");
	body = find("The pages you visited are removed from this computer. Bookmarks, cookies and signed-in sites stay.");
	check(view.sheet && find("Clear history?") != NULL && body != NULL, "c5 the card with its title and words");
	check(find("Last hour") != NULL && find("Today") != NULL && find("Last 7 days") != NULL && find("All time") != NULL &&
	    find("Clear") != NULL && find("Cancel") != NULL, "c5 the four times and the two buttons");
	check(rows_drawn == 0U && find("Cats") == NULL && find("Search history") == NULL, "c5 nothing of the list behind it");
	check(view.span == LIBRARY_SPAN_HOUR, "c6 the last hour first");
	write_picture("clear-card", width, height);
	check(library_view_row_at(&view, &style, width, height, MAIN_X, row_y(1)) == -1, "c5 no row under the card for a middle press");

	press(KEY_DELETE_CODE, 0U);
	check(chosen.kind == LIBRARY_ACT_NONE, "c5 Delete removes nothing behind the card");
	press(KEY_ENTER_CODE, 0U);
	check(!view.sheet && chosen.kind == LIBRARY_ACT_NONE, "c7 Enter is Cancel's, and opens no page");
	press(KEY_ENTER_CODE, 0U);
	check(view.sheet, "c7 the keyboard came back to Clear History...");
	press(KEY_ESC_CODE, 0U);
	check(!view.sheet && chosen.kind == LIBRARY_ACT_NONE && view.rows.count == 9U, "c7 Esc clears nothing");
	frames();
	click_words("Clear History...");
	click_words("Cancel");
	check(!view.sheet && chosen.kind == LIBRARY_ACT_NONE, "c7 Cancel clears nothing");

	for (index = 0U; index < 4U; index++) {
		view_start();
		take_sample();
		frames();
		click_words("Clear History...");
		click_words(spans[index]);
		check(view.span == (int)index, spans[index]);
		click_words("Clear");
		check(chosen.kind == LIBRARY_ACT_ERASE && chosen.erase.from_ms == from[index] && chosen.erase.to_ms == INT64_MAX &&
		    chosen_url[0] == '\0' && chosen_host[0] == '\0' && !view.sheet && view.busy, "c6 Clear asks for that time");
		click_words("Clear History...");
		check(!view.sheet, "c10 no card while the removal runs");
	}

	view_start();
	memset(&list, 0, sizeof(list));
	library_view_take(&view, &list, 0, NOW_MS);
	frames();
	click_words("Clear History...");
	check(!view.sheet && find("No pages yet") != NULL, "c13 nothing to clear with an empty history");

	/* The card in a narrow window: its words broken into lines inside the panel. */
	width = 400;
	height = 360;
	view_start();
	take_sample();
	frames();
	click_words("Clear History...");
	inside = 1;
	for (item = 0U; item < drawn_count; item++) {
		if (drawn[item].x < 8 || drawn[item].x + drawn[item].width > width - 8 || drawn[item].baseline > height - 8)
			inside = 0;
	}
	check(view.sheet && inside && find("Cancel") != NULL, "c5 the card fits a narrow window");
	write_picture("clear-card-narrow", width, height);
	width = 900;
	height = 620;
}

/* The glass panel, and the pictures in each appearance and scale. */
static void
test_pictures(void)
{
	static const unsigned scales[] = { 96U, 144U, 192U };
	static const char *const names[] = { "light", "dark" };
	struct kl_glass_panel panels[LIBRARY_PANELS];
	char name[64];
	unsigned appearance;
	unsigned index;
	unsigned item;
	int inside;
	size_t count;

	width = 720;
	height = 480;
	view_start();
	frames();
	count = library_view_panels(&view, 720, 480, panels, LIBRARY_PANELS);
	check(count == 2U && panels[0].x == 8 && panels[0].y == 8 && panels[0].width == 200 && panels[0].height == 464 &&
	    panels[0].radius == 16, "13 the left panel's glass");
	check(count == 2U && panels[1].x == 216 && panels[1].y == 8 && panels[1].width == 496 && panels[1].height == 464,
	    "13 the right panel's glass beside it, 8 apart");

	width = 720;
	height = 480;
	for (appearance = 0U; appearance < 2U; appearance++) {
		appearance_now = KL_APPEARANCE_LIGHT;
		if (appearance == 1U)
			appearance_now = KL_APPEARANCE_DARK;
		keiui_theme_set(appearance_now, 0U);
		style.theme = kl_theme_default();
		for (index = 0U; index < 3U; index++) {
			scale_now = scales[index];
			view_start();
			take_sample();
			frames();
			click(MAIN_X, row_y(2));
			inside = 1;
			for (item = 0U; item < drawn_count; item++) {
				if (drawn[item].x < 8 || drawn[item].x + drawn[item].width > width - 8)
					inside = 0;
			}
			(void)snprintf(name, sizeof(name), "%s-%u", names[appearance], scale_now);
			check(inside && drawn_count > 10U, "15 the words stay inside the panel");
			write_picture(name, width * (int)scale_now / 96, height * (int)scale_now / 96);
		}
	}
	appearance_now = KL_APPEARANCE_LIGHT;
	keiui_theme_set(appearance_now, 0U);
	style.theme = kl_theme_default();
	scale_now = 96U;

	/* A narrow window. */
	width = 400;
	view_start();
	take_sample();
	frames();
	write_picture("narrow", width, height);
	width = 900;
	height = 620;
}

/* Case 14: 50,000 visits draw only the rows that show, soon enough. */
static void
test_speed(void)
{
	struct history_list list;
	struct timespec before;
	struct timespec after;
	char url[64];
	long long spent;
	int visible;
	int i;

	view_start();
	memset(&list, 0, sizeof(list));
	for (i = 0; i < 50000; i++) {
		(void)snprintf(url, sizeof(url), "https://example.org/page/%d", i);
		add(&list, AT_1402 - (long long)i * 100000LL, url, "A title of a page");
	}
	library_view_take(&view, &list, 0, NOW_MS);
	frames();
	visible = height / style.theme->row_height + 2;
	check((int)rows_drawn > 0 && (int)rows_drawn <= visible, "14 only the rows that show are drawn");
	clock_gettime(CLOCK_MONOTONIC, &before);
	draw();
	clock_gettime(CLOCK_MONOTONIC, &after);
	spent = (after.tv_sec - before.tv_sec) * 1000LL + (after.tv_nsec - before.tv_nsec) / 1000000LL;
	printf("     a frame of 50,000 rows: %lld ms\n", spent);
	check(spent < 50, "14 a frame of 50,000 rows within 50 ms");
}

/* The text drawn with these words in the right panel of the last frame, or NULL. */
static const struct drawn *
find_main(
	const char *words)
{
	unsigned index;

	for (index = 0U; index < drawn_count; index++) {
		if (drawn[index].x > 208 && strcmp(drawn[index].text, words) == 0)
			return &drawn[index];
	}
	return NULL;
}

/* Adds a folder (url NULL) or a page to the sample's bookmarks and gives its id. */
static uint32_t
mark(
	uint32_t parent,
	const char *url,
	const char *title)
{
	struct bookmark_change change;

	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_ADD;
	change.parent = parent;
	change.url = url;
	change.title = title;
	change.when_ms = NOW_MS;
	assert(bookmark_apply(&marks, &change) == 0);
	return change.id;
}

/* The sample's bookmarks shown at their root: Work (with Docs and a page in it), Empty and a page. */
static void
marks_start(void)
{
	uint32_t work;
	uint32_t docs;

	bookmark_release(&marks);
	work = mark(BOOKMARK_ROOT, NULL, "Work");
	docs = mark(work, NULL, "Docs");
	(void)mark(docs, "https://docs.example/manual", "Manual");
	(void)mark(work, "https://tracker.example/", "Tracker");
	(void)mark(BOOKMARK_ROOT, NULL, "Empty");
	(void)mark(BOOKMARK_ROOT, "https://cats.example/", "Cats site");
	view_start();
	take_sample();
	library_view_bookmarks(&view, &marks);
	library_view_go(&view, BOOKMARK_ROOT);
	frames();
}

/* The bookmarks: the left panel, folders and pages, the search, and narrow windows. */
static void
test_bookmarks(void)
{
	struct kl_glass_panel panels[LIBRARY_PANELS];
	const struct drawn *root;
	const struct drawn *work;
	const struct drawn *docs;
	struct bookmark_change change;
	size_t count;
	uint32_t work_id;
	int control;

	/* The left panel: the two rows and the folders, deeper ones further right. */
	marks_start();
	root = find("Bookmarks");
	work = find("Work");
	docs = find("Docs");
	check(find("History") != NULL && root != NULL && work != NULL && find("Empty") != NULL, "b1 the two rows and the folders");
	check(root != NULL && work != NULL && docs != NULL && work->x == root->x + 16 && docs->x == work->x + 16, "b1 each depth 16 further right");
	check(rows_drawn == 3U && find_main("Work") != NULL && find_main("Cats site") != NULL && find_main("cats.example") != NULL,
	    "b4 the root's folders and pages in the file's order, a page with its host");
	check(find("Clear History...") == NULL && find("Search bookmarks") != NULL, "b12 b7 no Clear History... among the bookmarks");
	write_picture("bookmarks-wide", width, height);
	work_id = marks.items[0].id;

	/* A folder's row goes into it. */
	click(MAIN_X, row_y(0));
	click_again(MAIN_X, row_y(0));
	check(view.place == (int)work_id && rows_drawn == 2U && find_main("Docs") != NULL && find_main("Tracker") != NULL, "b5 a folder opens in the list");
	check(chosen.kind == LIBRARY_ACT_NONE, "b5 and opens no page");

	/* A page's row opens it, behind with Control. */
	click(MAIN_X, row_y(1));
	click_again(MAIN_X, row_y(1));
	check(chosen.kind == LIBRARY_ACT_OPEN && strcmp(chosen_url, "https://tracker.example/") == 0, "b6 a double click opens");
	control = view.control;
	view.control = 1;
	click(MAIN_X, row_y(1));
	click_again(MAIN_X, row_y(1));
	check(chosen.kind == LIBRARY_ACT_OPEN_BEHIND, "b6 with Control held it opens behind");
	view.control = control;
	press(KEY_ENTER_CODE, KL_MOD_CTRL);
	check(chosen.kind == LIBRARY_ACT_OPEN_BEHIND && strcmp(chosen_url, "https://tracker.example/") == 0, "b6 Control with Enter opens behind");
	press(KEY_DELETE_CODE, 0U);
	check(chosen.kind == LIBRARY_ACT_CHANGE && chosen.change.kind == BOOKMARK_REMOVE, "b6 Delete asks to remove the bookmark");

	/* The search finds pages of every folder and folders by name. */
	marks_start();
	click(MAIN_X, 8 + 12 + style.theme->control_height / 2);
	press(KEY_M, 0U);
	press(KEY_A, 0U);
	press(KEY_N, 0U);
	check(rows_drawn == 1U && find_main("Manual") != NULL, "b7 a page deep in a folder is found by its title");
	marks_start();
	click(MAIN_X, 8 + 12 + style.theme->control_height / 2);
	press(KEY_D, 0U);
	press(KEY_O, 0U);
	press(KEY_C, 0U);
	check(find_main("Docs") != NULL && find_main("Manual") != NULL && rows_drawn == 2U, "b7 a folder by its name and a page by its URL");

	/* An empty folder, and bookmarks that cannot be read. */
	marks_start();
	click(MAIN_X, row_y(1));
	click_again(MAIN_X, row_y(1));
	check(rows_drawn == 0U && find("No bookmarks here") != NULL, "b8 an empty folder says so");
	view_start();
	view.bookmarks_error = EACCES;
	library_view_bookmarks(&view, NULL);
	library_view_go(&view, BOOKMARK_ROOT);
	frames();
	check(find("Bookmarks cannot be read.") != NULL, "b8 bookmarks that cannot be read say so");

	/* A folder shown that is taken away gives way to the root. */
	marks_start();
	click(MAIN_X, row_y(0));
	click_again(MAIN_X, row_y(0));
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_REMOVE;
	change.id = work_id;
	assert(bookmark_apply(&marks, &change) == 0);
	library_view_bookmarks(&view, &marks);
	frames();
	check(view.place == (int)BOOKMARK_ROOT && find_main("Cats site") != NULL && find("Work") == NULL, "b5 a folder gone shows the root");

	/* Narrower: the left panel gives way, then goes, with a button that changes places. */
	marks_start();
	width = 480;
	style.glass = 1;
	frames();
	count = library_view_panels(&view, width, height, panels, LIBRARY_PANELS);
	check(count == 2U && panels[0].width == 156 && panels[1].width == 300, "b3 the right panel keeps 300");
	style.glass = 0;
	width = 400;
	frames();
	count = library_view_panels(&view, width, height, panels, LIBRARY_PANELS);
	check(count == 1U && find("History") == NULL && find_main("Cats site") == NULL && find("Cats site") != NULL, "b3 a narrow window has no left panel");
	write_picture("bookmarks-narrow", width, height);
	click(8 + 12 + style.theme->control_height / 2, 8 + 12 + style.theme->control_height / 2);
	check(view.place == LIBRARY_PLACE_HISTORY && find("Cats") != NULL, "b3 the button goes to the history");
	click(8 + 12 + style.theme->control_height / 2, 8 + 12 + style.theme->control_height / 2);
	check(view.place == (int)BOOKMARK_ROOT && find("Cats site") != NULL, "b3 and back to the bookmarks");
	width = 900;

	/* The dark appearance. */
	appearance_now = KL_APPEARANCE_DARK;
	keiui_theme_set(appearance_now, 0U);
	style.theme = kl_theme_default();
	marks_start();
	write_picture("bookmarks-dark", width, height);
	appearance_now = KL_APPEARANCE_LIGHT;
	keiui_theme_set(appearance_now, 0U);
	style.theme = kl_theme_default();
}

/* Gives the keyboard to a sheet's widget and presses a key. */
static void
sheet_key(
	uint32_t id,
	uint32_t key,
	unsigned modifiers)
{
	view.focus_wanted = id;
	frames();
	press(key, modifiers);
}

/* Clicks a row of the list, which gives it the keyboard. */
static void
select_row(
	int row)
{
	click(MAIN_X, row_y(row));
}

/* The sheet that edits a bookmark or a folder, and its answers. */
static void
test_edit(void)
{
	struct kl_menu_entry rows[LIBRARY_MENU_ROWS];
	struct library_act act;
	struct bookmark_change change;
	const struct bookmark *item;
	size_t count;
	uint32_t page_id;
	uint32_t work_id;

	/* F2 on a bookmark: its name and address; Enter in the name saves them. */
	marks_start();
	work_id = marks.items[0].id;
	page_id = bookmark_of_url(&marks, "https://cats.example/")->id;
	select_row(2);
	press(KEY_F2_CODE, 0U);
	check(view.sheet == LIBRARY_SHEET_EDIT && find("Edit Bookmark") != NULL && find("Name") != NULL && find("Address") != NULL, "e1 F2 opens the sheet of a bookmark");
	check(strcmp(view.name.text, "Cats site") == 0 && strcmp(view.address.text, "https://cats.example/") == 0, "e1 with its name and address");
	check(rows_drawn == 0U && find_main("Work") == NULL, "e0 the sheet stands in place of the list");
	write_picture("edit-sheet", width, height);
	press(KEY_M, 0U);
	changes_asked = 0U;
	press(KEY_ENTER_CODE, 0U);
	check(changes_asked == 1U && chosen.change.kind == BOOKMARK_EDIT && chosen.change.id == page_id && strcmp(chosen_title, "Cats sitem") == 0,
	    "e3 Enter saves the name");
	check(chosen.change.url == NULL, "e3 an address left as it was is kept");

	/* While it waits nothing more is asked, and Esc does not leave. */
	press(KEY_ENTER_CODE, 0U);
	press(KEY_ESC_CODE, 0U);
	check(changes_asked == 1U && view.sheet == LIBRARY_SHEET_EDIT, "e3 nothing more while the change waits");

	/* A failure keeps the sheet and says why. */
	library_view_answer(&view, EACCES, 0U);
	frames();
	check(view.sheet == LIBRARY_SHEET_EDIT && find("The bookmark could not be saved.") != NULL, "e11 a failed change keeps the sheet");

	/* A success closes it, the same item chosen. */
	press(KEY_ENTER_CODE, 0U);
	check(changes_asked == 2U, "e11 it can be asked again");
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_EDIT;
	change.id = page_id;
	change.title = "Cats sitem";
	assert(bookmark_apply(&marks, &change) == 0);
	library_view_bookmarks(&view, &marks);
	library_view_answer(&view, 0, 0U);
	frames();
	check(view.sheet == LIBRARY_SHEET_NONE && view.list.selected == 2 && view.chosen_id == page_id && find_main("Cats sitem") != NULL,
	    "e12 after saving the item stays chosen");

	/* An empty name takes the address; an empty address cannot be saved. */
	press(KEY_F2_CODE, 0U);
	kl_field_set(&view.name, "  ");
	changes_asked = 0U;
	sheet_key(LIBRARY_ID_NAME, KEY_ENTER_CODE, 0U);
	check(changes_asked == 1U && strcmp(chosen_title, "https://cats.example/") == 0, "e3 an empty name takes the address");
	library_view_answer(&view, 0, 0U);
	frames();
	press(KEY_F2_CODE, 0U);
	kl_text_area_set(&view.address, "");
	changes_asked = 0U;
	sheet_key(LIBRARY_ID_NAME, KEY_ENTER_CODE, 0U);
	click_words("Save");
	check(changes_asked == 0U && view.sheet == LIBRARY_SHEET_EDIT, "e4 an empty address is not saved");

	/* Words for a search and schemes a bookmark does not keep are no address. */
	kl_text_area_set(&view.address, "cats and dogs");
	sheet_key(LIBRARY_ID_ADDRESS, KEY_ENTER_CODE, 0U);
	kl_text_area_set(&view.address, "javascript:alert(1)");
	sheet_key(LIBRARY_ID_ADDRESS, KEY_ENTER_CODE, 0U);
	kl_text_area_set(&view.address, "about:blank");
	sheet_key(LIBRARY_ID_ADDRESS, KEY_ENTER_CODE, 0U);
	click_words("Save");
	check(changes_asked == 0U, "e4 words, javascript: and about: are not saved");
	check(strchr(view.address.text, '\n') == NULL, "e4 Enter leaves the address one line");

	/* A host name takes the scheme the URL's field gives it, and a user's name is not kept. */
	kl_text_area_set(&view.address, "example.com");
	sheet_key(LIBRARY_ID_ADDRESS, KEY_ENTER_CODE, 0U);
	check(changes_asked == 1U && strcmp(chosen_url, "https://example.com/") == 0, "e4 a host name is read as the URL's field reads it");
	library_view_answer(&view, EIO, 0U);
	frames();
	kl_text_area_set(&view.address, "https://me:secret@example.com/a");
	sheet_key(LIBRARY_ID_ADDRESS, KEY_ENTER_CODE, 0U);
	check(changes_asked == 2U && strcmp(chosen_url, "https://example.com/a") == 0, "e4 a user's name is taken out");
	library_view_answer(&view, EIO, 0U);
	frames();

	/* A pasted line break goes, and Cancel leaves with nothing asked. */
	kl_text_area_set(&view.address, "https://a.example/\n");
	view.focus_wanted = LIBRARY_ID_ADDRESS;
	frames();
	press(KEY_M, 0U);
	check(strcmp(view.address.text, "https://a.example/m") == 0, "e4 line breaks are taken out");
	changes_asked = 0U;
	click_words("Cancel");
	check(view.sheet == LIBRARY_SHEET_NONE && changes_asked == 0U && view.list.selected == 2, "e0 Cancel returns to the list");
	press(KEY_F2_CODE, 0U);
	press(KEY_ESC_CODE, 0U);
	check(view.sheet == LIBRARY_SHEET_NONE, "e0 Esc returns to the list");
	press(KEY_F2_CODE, 0U);
	click_words("History");
	check(view.sheet == LIBRARY_SHEET_NONE && view.place == LIBRARY_PLACE_HISTORY, "e0 another place returns to its list");

	/* F2 is the list's alone. */
	marks_start();
	click(MAIN_X, 8 + 12 + style.theme->control_height / 2);
	view.list.selected = 2;
	press(KEY_F2_CODE, 0U);
	check(view.sheet == LIBRARY_SHEET_NONE, "e1 F2 in the search edits nothing");

	/* A folder has a name alone. */
	marks_start();
	select_row(0);
	press(KEY_F2_CODE, 0U);
	check(view.sheet == LIBRARY_SHEET_EDIT && find("Rename Folder") != NULL && find("Address") == NULL, "e1 a folder has a name alone");
	kl_field_set(&view.name, "");
	changes_asked = 0U;
	sheet_key(LIBRARY_ID_NAME, KEY_ENTER_CODE, 0U);
	click_words("Save");
	check(changes_asked == 0U, "e3 a folder's empty name is not saved");
	kl_field_set(&view.name, "Office");
	sheet_key(LIBRARY_ID_NAME, KEY_ENTER_CODE, 0U);
	check(changes_asked == 1U && chosen.change.kind == BOOKMARK_EDIT && chosen.change.id == work_id && chosen.change.url == NULL && strcmp(chosen_title, "Office") == 0,
	    "e3 a folder is renamed");

	/* The row's menu: "Edit..." opens the sheet. */
	marks_start();
	library_view_context(&view, MAIN_X, row_y(2));
	frames();
	count = library_view_menu_rows(&view, rows, LIBRARY_MENU_ROWS);
	check(chosen.kind == LIBRARY_ACT_MENU && count == 7U && strcmp(rows[0].label, "Open") == 0 && strcmp(rows[2].label, "Copy Link") == 0 &&
	    rows[3].type == KL_MENU_ITEM_SEPARATOR && strcmp(rows[4].label, "Edit...") == 0 && rows[4].action == LIBRARY_MENU_EDIT &&
	    strcmp(rows[5].label, "Move To...") == 0 && rows[5].action == LIBRARY_MENU_MOVE && strcmp(rows[6].label, "Delete") == 0 &&
	    rows[6].action == LIBRARY_MENU_DELETE, "e13 a bookmark's menu");
	library_view_menu(&view, LIBRARY_MENU_EDIT, &act);
	frames();
	check(view.sheet == LIBRARY_SHEET_EDIT && strcmp(view.name.text, "Cats site") == 0, "e1 Edit... opens the sheet");

	/* In the search's results too. */
	marks_start();
	click(MAIN_X, 8 + 12 + style.theme->control_height / 2);
	press(KEY_M, 0U);
	press(KEY_A, 0U);
	press(KEY_N, 0U);
	select_row(0);
	press(KEY_F2_CODE, 0U);
	check(view.sheet == LIBRARY_SHEET_EDIT && strcmp(view.name.text, "Manual") == 0, "e9 F2 among the results edits");

	/* Removed by another browser before the save, or while the sheet shows. */
	marks_start();
	page_id = bookmark_of_url(&marks, "https://cats.example/")->id;
	select_row(2);
	press(KEY_F2_CODE, 0U);
	sheet_key(LIBRARY_ID_NAME, KEY_ENTER_CODE, 0U);
	library_view_answer(&view, ENOENT, 0U);
	frames();
	check(view.sheet == LIBRARY_SHEET_NONE && find("The bookmark is no longer there.") != NULL, "e10 a bookmark gone at the save is said");
	library_view_quiet(&view);
	frames();
	select_row(2);
	press(KEY_F2_CODE, 0U);
	check(view.sheet == LIBRARY_SHEET_EDIT && view.target == page_id, "e10 a sheet shows for it");
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_REMOVE;
	change.id = page_id;
	assert(bookmark_apply(&marks, &change) == 0);
	library_view_bookmarks(&view, &marks);
	frames();
	check(view.sheet == LIBRARY_SHEET_NONE && find("The bookmark is no longer there.") != NULL, "e10 one gone while its sheet shows is said");
	item = bookmark_find(&marks, change.id);
	check(item == NULL, "e10 and it is gone");
}

/* "New Folder": the sheet, the change and its answer. */
static void
test_new_folder(void)
{
	struct bookmark_change change;
	uint32_t work_id;
	uint32_t made;

	/* The button beside the search, in a folder. */
	marks_start();
	work_id = marks.items[0].id;
	click(MAIN_X, row_y(0));
	click_again(MAIN_X, row_y(0));
	click_words("New Folder");
	check(view.sheet == LIBRARY_SHEET_FOLDER && find("Name") != NULL && find("Address") == NULL, "e2 New Folder opens its sheet");
	check(strcmp(view.name.text, "New Folder") == 0 && view.name.anchor == 0U && view.name.caret == view.name.length, "e2 the name selected");
	press(KEY_C, 0U);
	changes_asked = 0U;
	press(KEY_ENTER_CODE, 0U);
	check(changes_asked == 1U && chosen.change.kind == BOOKMARK_ADD && chosen.change.parent == work_id && chosen.change.url == NULL &&
	    chosen.change.before == 0U && strcmp(chosen_title, "c") == 0, "e2 a folder is added at the end of the folder shown");

	/* The new folder comes, is chosen, and the sheet goes. */
	change = chosen.change;
	change.title = "c";
	assert(bookmark_apply(&marks, &change) == 0);
	made = change.id;
	library_view_bookmarks(&view, &marks);
	library_view_answer(&view, 0, made);
	frames();
	check(view.sheet == LIBRARY_SHEET_NONE && view.list.selected == 2 && view.chosen_id == made && find_main("c") != NULL, "e2 and chosen in the list");

	/* A blank name is not saved. */
	click_words("New Folder");
	press(KEY_BACKSPACE_CODE, 0U);
	changes_asked = 0U;
	press(KEY_ENTER_CODE, 0U);
	click_words("Save");
	check(changes_asked == 0U && view.sheet == LIBRARY_SHEET_FOLDER, "e3 a new folder without a name is not made");
	press(KEY_ESC_CODE, 0U);

	/* The folder shown removed while the sheet names one in it. */
	click_words("New Folder");
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_REMOVE;
	change.id = work_id;
	assert(bookmark_apply(&marks, &change) == 0);
	library_view_bookmarks(&view, &marks);
	frames();
	check(view.sheet == LIBRARY_SHEET_NONE && find("The bookmark is no longer there.") != NULL, "e10 a folder gone takes its sheet away");
}

/* The middle of a row of the left panel. */
static int
side_y(
	int row)
{
	return 16 + style.theme->row_height * row + style.theme->row_height / 2;
}

/* The id of the folder of a title. */
static uint32_t
id_of_folder(
	const char *title)
{
	size_t index;

	for (index = 0U; index < marks.count; index++) {
		if (marks.items[index].url == NULL && strcmp(marks.items[index].title, title) == 0)
			return marks.items[index].id;
	}
	assert(0);
	return 0U;
}

/* Makes the change asked, gives the view the new bookmarks and answers it. */
static void
apply_answer(void)
{
	struct bookmark_change change;

	change = chosen.change;
	assert(bookmark_apply(&marks, &change) == 0);
	library_view_bookmarks(&view, &marks);
	library_view_answer(&view, 0, 0U);
	frames();
}

/* Delete: a bookmark and an empty folder at once, a folder with something in it after a question. */
static void
test_delete(void)
{
	struct library_act act;
	struct library_act removal;
	uint32_t tracker;
	uint32_t empty;

	/* A bookmark in a folder goes at once, the next row chosen. */
	marks_start();
	click(MAIN_X, row_y(0));
	click_again(MAIN_X, row_y(0));
	select_row(0);
	changes_asked = 0U;
	press(KEY_DELETE_CODE, 0U);
	check(view.sheet == LIBRARY_SHEET_DELETE && find("Delete \"Docs\"?") != NULL && find("The bookmarks in this folder are deleted too.") != NULL,
	    "e5 the question names the folder");
	check(changes_asked == 0U, "e5 nothing is removed before the answer");
	write_picture("delete-question", width, height);
	press(KEY_ESC_CODE, 0U);
	check(view.sheet == LIBRARY_SHEET_NONE && changes_asked == 0U, "e5 Esc keeps it");
	press(KEY_DELETE_CODE, 0U);
	click_words("Cancel");
	check(view.sheet == LIBRARY_SHEET_NONE && changes_asked == 0U, "e5 Cancel keeps it");
	press(KEY_DELETE_CODE, 0U);
	click_words("Delete");
	check(view.sheet == LIBRARY_SHEET_NONE && changes_asked == 1U && chosen.change.kind == BOOKMARK_REMOVE && chosen.change.id == id_of_folder("Docs"),
	    "e5 Delete removes the folder");
	removal = chosen;
	press(KEY_DELETE_CODE, 0U);
	check(changes_asked == 1U, "e5 nothing more while it waits");
	tracker = bookmark_of_url(&marks, "https://tracker.example/")->id;
	chosen = removal;
	apply_answer();
	check(view.list.selected == 0 && view.chosen_id == tracker && view.shown_count == 1U, "e12 the next row is chosen");

	/* A bookmark goes at once; after the last row, the new last one. */
	press(KEY_DELETE_CODE, 0U);
	check(changes_asked == 2U && chosen.change.id == tracker && view.sheet == LIBRARY_SHEET_NONE, "e5 a bookmark goes without a question");
	apply_answer();
	check(view.shown_count == 0U && view.list.selected == -1, "e12 none left, none chosen");

	/* An empty folder goes at once; a failure is said. */
	marks_start();
	empty = id_of_folder("Empty");
	select_row(1);
	changes_asked = 0U;
	press(KEY_DELETE_CODE, 0U);
	check(changes_asked == 1U && chosen.change.id == empty && view.sheet == LIBRARY_SHEET_NONE, "e5 an empty folder goes without a question");
	library_view_answer(&view, EIO, 0U);
	frames();
	check(find("The bookmark could not be saved.") != NULL && view.list.selected == 1, "e11 a failed removal is said");

	/* The row's menu, and the results of a search. */
	marks_start();
	library_view_context(&view, MAIN_X, row_y(2));
	frames();
	changes_asked = 0U;
	library_view_menu(&view, LIBRARY_MENU_DELETE, &act);
	frames();
	check(changes_asked == 1U && chosen.change.kind == BOOKMARK_REMOVE, "e13 the menu's Delete");
	library_view_answer(&view, ENOENT, 0U);
	frames();
	check(find("The bookmark is no longer there.") != NULL, "e10 one already gone is said");
	marks_start();
	click(MAIN_X, 8 + 12 + style.theme->control_height / 2);
	press(KEY_M, 0U);
	press(KEY_A, 0U);
	press(KEY_N, 0U);
	select_row(0);
	changes_asked = 0U;
	press(KEY_DELETE_CODE, 0U);
	check(changes_asked == 1U && chosen.change.id == bookmark_of_url(&marks, "https://docs.example/manual")->id, "e9 Delete among the results");
}

/* "Move To..." and Alt with the arrows. */
static void
test_move(void)
{
	struct library_act act;
	const struct drawn *words;
	uint32_t work;
	uint32_t empty;
	uint32_t cats;

	/* A folder cannot go into itself or what is in it. */
	marks_start();
	work = id_of_folder("Work");
	empty = id_of_folder("Empty");
	cats = bookmark_of_url(&marks, "https://cats.example/")->id;
	select_row(0);
	library_view_context(&view, MAIN_X, row_y(0));
	frames();
	library_view_menu(&view, LIBRARY_MENU_MOVE, &act);
	frames();
	check(view.sheet == LIBRARY_SHEET_MOVE && view.target == work && find_main("Bookmarks") != NULL && find_main("Docs") != NULL && find_main("Empty") != NULL,
	    "e6 the sheet lists the folders");
	check(view.move_list.selected == 0, "e6 the folder it is in is chosen");
	write_picture("move-sheet", width, height);
	changes_asked = 0U;
	view.move_list.selected = 1;
	frames();
	press(KEY_ENTER_CODE, 0U);
	view.move_list.selected = 2;
	frames();
	press(KEY_ENTER_CODE, 0U);
	click_words("Move");
	check(changes_asked == 0U && view.sheet == LIBRARY_SHEET_MOVE, "e6 not into itself or a folder of it");
	words = find_main("Empty");
	if (words != NULL)
		click(words->x + 4, words->baseline - 4);
	check(view.move_list.selected == 3, "e6 a folder is chosen");
	click_words("Move");
	check(changes_asked == 1U && chosen.change.kind == BOOKMARK_MOVE && chosen.change.id == work && chosen.change.parent == empty && chosen.change.before == 0U,
	    "e6 Move moves it there");
	apply_answer();
	check(view.sheet == LIBRARY_SHEET_NONE && view.list.selected == 0 && view.chosen_id == empty, "e6 the sheet goes, the row at its place chosen");

	/* A bookmark from a folder to the root. */
	marks_start();
	click(MAIN_X, row_y(0));
	click_again(MAIN_X, row_y(0));
	select_row(1);
	library_view_context(&view, MAIN_X, row_y(1));
	frames();
	library_view_menu(&view, LIBRARY_MENU_MOVE, &act);
	frames();
	check(view.move_list.selected == 1, "e6 its folder chosen at first");
	view.move_list.selected = 0;
	frames();
	changes_asked = 0U;
	press(KEY_ENTER_CODE, 0U);
	check(changes_asked == 1U && chosen.change.parent == BOOKMARK_ROOT, "e6 to the root by Enter");
	library_view_answer(&view, EIO, 0U);
	frames();
	check(view.sheet == LIBRARY_SHEET_MOVE && find("The bookmark could not be saved.") != NULL, "e11 a failed move keeps the sheet");
	press(KEY_ESC_CODE, 0U);
	check(view.sheet == LIBRARY_SHEET_NONE, "e0 Esc leaves it");

	/* Alt with Down and Up: one step among the folder's items, nothing at the ends. */
	marks_start();
	select_row(0);
	changes_asked = 0U;
	press(KEY_UP_CODE, KL_MOD_ALT);
	check(changes_asked == 0U, "e7 the first item moves no further up");
	press(KEY_DOWN_CODE, KL_MOD_ALT);
	check(changes_asked == 1U && chosen.change.kind == BOOKMARK_MOVE && chosen.change.id == work && chosen.change.parent == BOOKMARK_ROOT && chosen.change.before == cats,
	    "e7 Alt+Down goes before the one after the next");
	apply_answer();
	check(view.list.selected == 1 && view.chosen_id == work, "e12 it stays chosen");
	press(KEY_DOWN_CODE, KL_MOD_ALT);
	check(changes_asked == 2U && chosen.change.before == 0U, "e7 to the last place");
	apply_answer();
	press(KEY_DOWN_CODE, KL_MOD_ALT);
	check(changes_asked == 2U, "e7 the last moves no further down");
	press(KEY_UP_CODE, KL_MOD_ALT);
	check(changes_asked == 3U && chosen.change.before == cats, "e7 Alt+Up goes before the one above");
	apply_answer();
	check(view.list.selected == 1, "e7 and it is there");

	/* Not among the results of a search. */
	marks_start();
	click(MAIN_X, 8 + 12 + style.theme->control_height / 2);
	press(KEY_D, 0U);
	press(KEY_O, 0U);
	press(KEY_C, 0U);
	select_row(0);
	changes_asked = 0U;
	press(KEY_DOWN_CODE, KL_MOD_ALT);
	check(changes_asked == 0U, "e9 Alt with the arrows does nothing among results");

	/* A removal answered after the person went elsewhere chooses no row there. */
	marks_start();
	select_row(2);
	changes_asked = 0U;
	press(KEY_DELETE_CODE, 0U);
	check(changes_asked == 1U, "e12 a removal asked");
	click_words("History");
	library_view_answer(&view, 0, 0U);
	frames();
	check(view.place == LIBRARY_PLACE_HISTORY && view.list.selected == -1, "e12 and no row chosen after going elsewhere");
}

/* The menu of a folder of the left panel. */
static void
test_side_menu(void)
{
	struct kl_menu_entry rows[LIBRARY_MENU_ROWS];
	struct library_act act;
	uint32_t work;
	uint32_t empty;
	size_t count;

	/* "Work": rename, delete (asking), a new folder in it. */
	marks_start();
	work = id_of_folder("Work");
	empty = id_of_folder("Empty");
	memset(&chosen, 0, sizeof(chosen));
	library_view_context(&view, 60, side_y(2));
	frames();
	count = library_view_menu_rows(&view, rows, LIBRARY_MENU_ROWS);
	check(chosen.kind == LIBRARY_ACT_MENU && count == 3U && strcmp(rows[0].label, "Rename...") == 0 && strcmp(rows[1].label, "Delete") == 0 &&
	    strcmp(rows[2].label, "New Folder") == 0, "e8 a folder's menu");
	library_view_menu(&view, LIBRARY_MENU_FOLDER_RENAME, &act);
	frames();
	check(view.sheet == LIBRARY_SHEET_EDIT && view.target == work && find("Rename Folder") != NULL, "e8 Rename... opens the sheet");
	press(KEY_ESC_CODE, 0U);
	library_view_context(&view, 60, side_y(2));
	frames();
	changes_asked = 0U;
	library_view_menu(&view, LIBRARY_MENU_FOLDER_DELETE, &act);
	frames();
	check(view.sheet == LIBRARY_SHEET_DELETE && find("Delete \"Work\"?") != NULL && changes_asked == 0U, "e8 Delete of a folder with bookmarks asks");
	click_words("Delete");
	check(changes_asked == 1U && chosen.change.id == work, "e8 and removes it");
	apply_answer();

	/* A new folder in "Empty"; the root's menu only makes one. */
	marks_start();
	empty = id_of_folder("Empty");
	library_view_context(&view, 60, side_y(4));
	frames();
	library_view_menu(&view, LIBRARY_MENU_FOLDER_NEW, &act);
	frames();
	changes_asked = 0U;
	press(KEY_ENTER_CODE, 0U);
	check(changes_asked == 1U && chosen.change.kind == BOOKMARK_ADD && chosen.change.parent == empty, "e8 New Folder in the folder");
	apply_answer();
	memset(&chosen, 0, sizeof(chosen));
	library_view_context(&view, 60, side_y(1));
	frames();
	count = library_view_menu_rows(&view, rows, LIBRARY_MENU_ROWS);
	check(chosen.kind == LIBRARY_ACT_MENU && count == 1U && strcmp(rows[0].label, "New Folder") == 0, "e8 the root's menu");

	/* "History" has none, and a long press asks for a folder's. */
	memset(&chosen, 0, sizeof(chosen));
	library_view_context(&view, 60, side_y(0));
	frames();
	check(chosen.kind == LIBRARY_ACT_NONE, "e8 History has no menu");
	memset(&chosen, 0, sizeof(chosen));
	now_us += 1000000U;
	(void)kl_ui_touch_down(ui, 1, now_us, now_us, 60, side_y(2));
	frames();
	now_us += 700000U;
	frames();
	(void)kl_ui_touch_up(ui, 1, now_us, now_us);
	frames();
	check(chosen.kind == LIBRARY_ACT_MENU && view.menu_side && view.place == (int)BOOKMARK_ROOT, "e8 a long press asks too, and goes nowhere");
}

/* The button beside the search that reads and writes a file of bookmarks, and what is said after. */
static void
test_file_menu(void)
{
	struct kl_menu_entry rows[LIBRARY_MENU_ROWS];
	struct library_act act;
	size_t count;
	int x;
	int y;

	/* The button at the right of the bookmarks' search asks for its menu. */
	marks_start();
	x = width - 8 - 12 - style.theme->control_height / 2;
	y = 8 + 12 + style.theme->control_height / 2;
	memset(&chosen, 0, sizeof(chosen));
	click(x, y);
	count = library_view_menu_rows(&view, rows, LIBRARY_MENU_ROWS);
	check(chosen.kind == LIBRARY_ACT_MENU && count == 2U && strcmp(rows[0].label, "Import...") == 0 && strcmp(rows[1].label, "Export...") == 0,
	    "h1 the button's menu reads and writes a file");
	library_view_menu(&view, LIBRARY_MENU_IMPORT, &act);
	check(act.kind == LIBRARY_ACT_IMPORT, "h2 Import... asks for a file to read");
	library_view_menu(&view, LIBRARY_MENU_EXPORT, &act);
	check(act.kind == LIBRARY_ACT_EXPORT, "h1 Export... asks for a file to write");

	/* A row's menu is the row's again after it. */
	library_view_context(&view, MAIN_X, row_y(2));
	frames();
	count = library_view_menu_rows(&view, rows, LIBRARY_MENU_ROWS);
	check(count > 2U && strcmp(rows[0].label, "Open") == 0, "h1 a row's menu is not the button's");

	/* While a file is in hand the button does nothing. */
	view.choosing = 1;
	view.redraw = 1;
	frames();
	memset(&chosen, 0, sizeof(chosen));
	click(x, y);
	check(chosen.kind == LIBRARY_ACT_NONE, "h1 and none while a file is chosen or read");

	/* What a reading did is said under the search, and the next input takes it away. */
	library_view_imported(&view, BOOKMARK_IMPORTED, 1U);
	frames();
	check(view.choosing == 0 && find("1 bookmark was imported.") != NULL, "h14 one bookmark imported is said");
	library_view_imported(&view, BOOKMARK_IMPORTED, 3U);
	frames();
	check(find("3 bookmarks were imported.") != NULL, "h14 and several");
	write_picture("bookmarks-imported", width, height);
	library_view_quiet(&view);
	frames();
	check(find("3 bookmarks were imported.") == NULL, "h14 until the person does something");
	library_view_imported(&view, BOOKMARK_IMPORT_TOO_MANY, 0U);
	frames();
	check(find("There are too many bookmarks in this file.") != NULL, "h9 too many");
	library_view_imported(&view, BOOKMARK_IMPORT_NONE, 0U);
	frames();
	check(find("No bookmarks were found in this file.") != NULL, "h10 none");
	library_view_imported(&view, BOOKMARK_IMPORT_UNREADABLE, 0U);
	frames();
	check(find("The file could not be read.") != NULL, "h11 unreadable");
	library_view_imported(&view, BOOKMARK_IMPORT_FAILED, 0U);
	frames();
	check(find("The bookmarks could not be imported.") != NULL, "h12 any other failure");
	library_view_exported(&view, EIO);
	frames();
	check(find("The bookmarks could not be exported.") != NULL, "h1 a writing that failed is said");
	library_view_exported(&view, 0);
	frames();
	check(view.message[0] == '\0' && view.notice[0] == '\0', "h1 and a success says nothing");

	/* The history has no such button. */
	click_words("History");
	memset(&chosen, 0, sizeof(chosen));
	click(x, y);
	check(chosen.kind != LIBRARY_ACT_MENU, "h1 the history has no such button");
}

/* Writes the canvas's pixels as a PPM picture. */
static void
write_picture(
	const char *name,
	int pixel_width,
	int pixel_height)
{
	char path[2048];
	FILE *file;
	uint32_t pixel;
	int i;

	(void)snprintf(path, sizeof(path), "%s/%s.ppm", out_dir, name);
	file = fopen(path, "wb");
	assert(file != NULL);
	fprintf(file, "P6\n%d %d\n255\n", pixel_width, pixel_height);
	for (i = 0; i < pixel_width * pixel_height; i++) {
		pixel = pixels[i];
		fputc((int)((pixel >> 16) & 0xffU), file);
		fputc((int)((pixel >> 8) & 0xffU), file);
		fputc((int)(pixel & 0xffU), file);
	}
	assert(fclose(file) == 0);
}

int
main(
	int argc,
	char **argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: browser-library-view-host-test OUTDIR FONT FALLBACK [speed]\n");
		return 2;
	}
	out_dir = argv[1];
	assert(kl_text_open(&text, argv[2], argv[3]) == 0);
	style.text = &text;
	style.theme = kl_theme_default();
	style.glass = 0;

	if (argc > 4) {
		test_speed();
	} else {
		test_rows();
		test_widths();
		test_words();
		test_search();
		test_open();
		test_remove();
		test_menu();
		test_file_menu();
		test_clear();
		test_pictures();
		test_bookmarks();
		test_edit();
		test_new_folder();
		test_delete();
		test_move();
		test_side_menu();
		test_japanese();
	}

	if (ui != NULL) {
		kl_ui_destroy(ui);
		library_view_release(&view);
	}
	bookmark_release(&marks);
	kl_canvas_release(&canvas);
	kl_text_close(&text);
	if (failures != 0) {
		printf("%d failed\n", failures);
		return 1;
	}
	return 0;
}
