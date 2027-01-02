/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Files' words in the display language: the lists' times and
 * sizes, the menus, the titlebar's controls, and the cards, questions and
 * headings drawn over the window.
 *
 * The strings Files draws are recorded through wrappers around libkeiland's
 * two drawing calls (--wrap); under a catalog none of them may stay in
 * English, except the names of files, of keys and of formats.  The catalogs
 * are the tree's own (userland/desktop/locale).
 */

#include "files.h"
#include "window.h"
#include "sha2.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* Marks parameters intentionally unused in host test stubs. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The window the cards are drawn in. */
#define TEST_WIDTH		1120
#define TEST_HEIGHT		720

/* The clock the lists' times are told against, and the times told (UTC). */
#define TEST_NOW		((time_t)1798632000)
#define TEST_TODAY		((time_t)1798627320)
#define TEST_YESTERDAY		((time_t)1798535100)
#define TEST_THIS_YEAR		((time_t)1798467600)
#define TEST_LAST_YEAR		((time_t)1766931600)

/* How many strings are recorded at most, and how long one is kept. */
#define TEST_DRAWN		512
#define TEST_TEXT		192

/* The checks made and those that failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The strings drawn since the last test_forget, in their order. */
static char test_drawn[TEST_DRAWN][TEST_TEXT];
static unsigned test_drawn_count;

/* The menus' and the titlebar's labels as they were last given. */
static char test_menu[TEST_DRAWN][TEST_TEXT];
static unsigned test_menu_count;
static char test_control[32][TEST_TEXT];
static unsigned test_control_count;

/* The strings that stay as they are in every language: names of files, keys, formats and people. */
static const char *const test_names[] = {
	"SHA-256", "Ctrl+N", "Ctrl+T  Ctrl+W", "Ctrl+Tab  Ctrl+Shift+Tab", "Ctrl+Shift+N", "Ctrl+L", "Ctrl+F",
	"Ctrl+C  X  V", "Ctrl+Z  Ctrl+Shift+Z", "Ctrl+D", "Ctrl+I", "F2", "Delete  Shift+Delete", "Space",
	"Backspace  Alt+Left", "Alt+Right", "Ctrl+Up", "Ctrl+1  Ctrl+2", "Ctrl+H", "Ctrl+Alt+P",
	"Copyright (C) 2026 Awe Morris", "awe", "root", "notes.txt",
	/* The format's name, the owner and group with their numbers, and the permissions of the test's file. */
	"TXT", "-rw-r--r-- (644)"
};

/* Times and the days they are named by, from another time in a time zone. */
static const struct {
	const char *zone;
	time_t when;
	time_t now;
	const char *words;
	const char *what;
} day_cases[] = {
	{ "UTC0", (time_t)1798761540, (time_t)1798761600, "Yesterday 23:59", "31 December on 1 January" },
	{ "UTC0", (time_t)1798675200, (time_t)1798847940, "Yesterday 00:00", "31 December, its first minute, late on 1 January" },
	{ "UTC0", (time_t)1798675140, (time_t)1798761600, "Dec 30, 2026", "30 December on 1 January" },
	{ "UTC0", (time_t)1767182400, (time_t)1798804800, "Dec 31, 2025", "31 December of the year before on 1 January" },
	{ "UTC0", (time_t)1735646400, (time_t)1735732800, "Yesterday 12:00", "31 December of a leap year" },
	{ "UTC0", (time_t)1709208000, (time_t)1709294400, "Yesterday 12:00", "29 February on 1 March" },
	{ "UTC0", (time_t)1709121600, (time_t)1709294400, "Feb 28 12:00", "28 February of a leap year on 1 March" },
	{ "UTC0", (time_t)1772280000, (time_t)1772366400, "Yesterday 12:00", "28 February on 1 March" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1774654200, (time_t)1774819800, "Yesterday 00:30", "the day before a day of 23 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1774737000, (time_t)1775168100, "Mar 28 23:30", "six days ago over a day of 23 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1774737000, (time_t)1775254500, "Mar 28 23:30", "a week ago over a day of 23 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1792879800, (time_t)1792968600, "Today 00:10", "the two ends of a day of 25 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1792879800, (time_t)1792969500, "Yesterday 00:10", "a day of 25 hours, the day after" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1792878600, (time_t)1792969500, "Oct 24 23:50", "two days ago over a day of 25 hours" },
	{ "UTC0", (time_t)1792843200, (time_t)1792760400, "Oct 24 12:00", "tomorrow" }
};

int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);

static void check(const char *name, int condition);
static void test_record(const char *string, size_t length);
static void test_forget(void);
static int test_english(const char *string);
static void check_no_english(const char *scene, char list[][TEST_TEXT], unsigned count);
static int test_has(char list[][TEST_TEXT], unsigned count, const char *string);
static void test_language(const char *language);
static void test_times(void);
static void test_days(void);
static void test_menus(void);
static void test_cards(struct fm_app *app, struct kl_canvas *canvas, const char *folder, const char *language);
static void test_titles(struct fm_app *app, struct kl_canvas *canvas, const char *language);
static void test_buttons(struct fm_app *app, const char *scene, int left, int right);

/*
 * Runs the checks: the fonts, then a scratch directory under which the
 * test's HOME and folders are made.
 */
int
main(
	int argc,
	char **argv)
{
	static struct fm_app app;
	static struct kl_text text;
	static uint32_t pixels[TEST_WIDTH * TEST_HEIGHT];
	static const char *const languages[] = { "de", "es", "fr", "zh", "ja" };
	struct kl_canvas canvas;
	char home[FM_PATH_MAX];
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	unsigned index;
	int error;
	int descriptor;

	/* The fonts and the scratch directory the script made. */
	if (argc != 4) {
		fprintf(stderr, "usage: files-words-host-test FONT FALLBACK DIRECTORY\n");
		return 2;
	}

	/* Times are told in UTC; the home is the test's own. */
	(void)setenv("TZ", "UTC0", 1);
	tzset();
	(void)snprintf(home, sizeof(home), "%s/home", argv[3]);
	(void)snprintf(folder, sizeof(folder), "%s/home/dest", argv[3]);
	(void)mkdir(home, 0755);
	(void)mkdir(folder, 0755);
	(void)setenv("HOME", home, 1);
	(void)unsetenv("XDG_CONFIG_HOME");
	(void)snprintf(path, sizeof(path), "%s/notes.txt", folder);
	descriptor = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
	if (descriptor < 0)
		return 2;
	(void)close(descriptor);

	/* The fonts and Files itself. */
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0)
		return 2;
	fm_palette_set();
	error = fm_app_init(&app, &text, folder);
	if (error != 0)
		return 2;
	(void)snprintf(app.user, sizeof(app.user), "awe");
	app.wall = TEST_NOW;
	app.now = 1000000U;
	app.width = TEST_WIDTH;
	app.height = TEST_HEIGHT;
	app.scale = KL_SCALE_BASE;
	error = kl_canvas_init(&canvas, pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0)
		return 2;
	kl_canvas_set_scale(&canvas, KL_SCALE_BASE);

	/* The times and sizes, and the menus and titlebar, in English and in Japanese. */
	test_times();
	test_days();
	test_menus();

	/* The cards, questions and headings in every language; Japanese is checked for English left over. */
	for (index = 0; index < sizeof(languages) / sizeof(languages[0]); index++) {
		test_language(languages[index]);
		test_cards(&app, &canvas, folder, languages[index]);
		test_titles(&app, &canvas, languages[index]);
	}

	/* The end. */
	kl_canvas_release(&canvas);
	kl_text_close(&text);
	fm_app_release(&app);
	printf("files-words-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("files-words-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: all checks passed. */
	printf("files-words-host-test: PASS\n");
	return 0;
}

/* Records one check outcome and logs any failure immediately. */
static void
check(
	const char *name,
	int condition)
{
	/* Counts checks and prints a line for each failure. */
	test_checks++;
	if (condition != 0)
		return;
	test_failures++;
	printf("FAIL: %s\n", name);
}

/* Keeps one drawn string, cut to the record's size. */
static void
test_record(
	const char *string,
	size_t length)
{
	/* Past the record's size, strings are not kept. */
	if (test_drawn_count >= TEST_DRAWN)
		return;
	if (length >= TEST_TEXT)
		length = TEST_TEXT - 1;
	memcpy(test_drawn[test_drawn_count], string, length);
	test_drawn[test_drawn_count][length] = '\0';
	test_drawn_count++;
}

/* Forgets the strings drawn. */
static void
test_forget(
	void)
{
	test_drawn_count = 0U;
}

/* Tells whether a string is still English: two letters of ASCII in a row, no byte beyond ASCII, not a name. */
static int
test_english(
	const char *string)
{
	size_t index;
	unsigned index_name;
	int letters;
	int word;
	int same;

	/* A byte beyond ASCII marks a translation; a slash a path or a type; a user@ or a name of the list stays. */
	letters = 0;
	word = 0;
	for (index = 0; string[index] != '\0'; index++) {
		if (((unsigned char)string[index] & 0x80U) != 0U || string[index] == '/')
			return 0;
		if ((string[index] >= 'a' && string[index] <= 'z') || (string[index] >= 'A' && string[index] <= 'Z')) {
			letters++;
			if (letters >= 2)
				word = 1;
		} else {
			letters = 0;
		}
	}
	/* The owner and the group are the test's own user. */
	same = strncmp(string, "awe (", 5U);
	if (same == 0)
		return 0;
	for (index_name = 0; index_name < sizeof(test_names) / sizeof(test_names[0]); index_name++) {
		if (strcmp(string, test_names[index_name]) == 0)
			return 0;
	}

	/* Succeeded: it is English when it has a word. */
	return word;
}

/* Fails for each string of a list that is still English. */
static void
check_no_english(
	const char *scene,
	char list[][TEST_TEXT],
	unsigned count)
{
	char name[512];
	unsigned index;

	/* A list that drew nothing would pass for nothing. */
	(void)snprintf(name, sizeof(name), "%s drew something", scene);
	check(name, count != 0U);
	for (index = 0; index < count; index++) {
		if (test_english(list[index]) == 0)
			continue;
		(void)snprintf(name, sizeof(name), "%s left in English: \"%s\"", scene, list[index]);
		check(name, 0);
	}
}

/* Tells whether a list has a string. */
static int
test_has(
	char list[][TEST_TEXT],
	unsigned count,
	const char *string)
{
	unsigned index;

	for (index = 0; index < count; index++) {
		if (strcmp(list[index], string) == 0)
			return 1;
	}

	/* It does not. */
	return 0;
}

/* Reads Files' catalogs in a language from the tree; "en" reads none. */
static void
test_language(
	const char *language)
{
	int error;

	/* English is the absence of a catalog. */
	if (strcmp(language, "en") == 0) {
		kl_tr_close();
		return;
	}
	error = kl_tr_open_directory("userland/desktop/locale", "files", language);
	check("the catalog is read", error == 0);
}

/* The days' names over the end of a year, in a leap year and over days of 23 and 25 hours. */
static void
test_days(
	void)
{
	char text[96];
	size_t at;
	int differs;

	/* Each case in its zone. */
	test_language("en");
	for (at = 0; at < sizeof(day_cases) / sizeof(day_cases[0]); at++) {
		(void)setenv("TZ", day_cases[at].zone, 1);
		tzset();
		fm_time_text(day_cases[at].when, day_cases[at].now, text, sizeof(text));
		differs = strcmp(text, day_cases[at].words);
		if (differs != 0)
			printf("  \"%s\", not \"%s\"\n", text, day_cases[at].words);
		check(day_cases[at].what, differs == 0);
	}

	/* The zone of the other tests. */
	(void)setenv("TZ", "UTC0", 1);
	tzset();
}

/* The lists' times and sizes, in English and Japanese. */
static void
test_times(
	void)
{
	char text[96];
	static const uint64_t sizes[] = { 0U, 1U, 3U, 812U, 2400U };
	static const char *const english_sizes[] = { "Zero bytes", "1 byte", "3 bytes", "812 bytes", "2.4 KB" };
	static const char *const japanese_sizes[] = { "0 \xe3\x83\x90\xe3\x82\xa4\xe3\x83\x88", "1 \xe3\x83\x90\xe3\x82\xa4\xe3\x83\x88", "3 \xe3\x83\x90\xe3\x82\xa4\xe3\x83\x88", "812 \xe3\x83\x90\xe3\x82\xa4\xe3\x83\x88", "2.4 KB" };
	unsigned index;

	/* English, as it has always been. */
	test_language("en");
	fm_time_text(TEST_TODAY, TEST_NOW, text, sizeof(text));
	check("en today", strcmp(text, "Today 10:42") == 0);
	fm_time_text(TEST_YESTERDAY, TEST_NOW, text, sizeof(text));
	check("en yesterday", strcmp(text, "Yesterday 09:05") == 0);
	fm_time_text(TEST_THIS_YEAR, TEST_NOW, text, sizeof(text));
	check("en this year", strcmp(text, "Dec 28 14:20") == 0);
	fm_time_text(TEST_LAST_YEAR, TEST_NOW, text, sizeof(text));
	check("en last year", strcmp(text, "Dec 28, 2025") == 0);
	for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		fm_dir_size_text(sizes[index], text, sizeof(text));
		check("en size", strcmp(text, english_sizes[index]) == 0);
	}

	/* Japanese: the year, then the month and the day. */
	test_language("ja");
	fm_time_text(TEST_TODAY, TEST_NOW, text, sizeof(text));
	check("ja today", strcmp(text, "\xe4\xbb\x8a\xe6\x97\xa5 10:42") == 0);
	fm_time_text(TEST_YESTERDAY, TEST_NOW, text, sizeof(text));
	check("ja yesterday", strcmp(text, "\xe6\x98\xa8\xe6\x97\xa5 09:05") == 0);
	fm_time_text(TEST_THIS_YEAR, TEST_NOW, text, sizeof(text));
	check("ja this year", strcmp(text, "12\xe6\x9c\x88" "28\xe6\x97\xa5 14:20") == 0);
	fm_time_text(TEST_LAST_YEAR, TEST_NOW, text, sizeof(text));
	check("ja last year", strcmp(text, "2025\xe5\xb9\xb4" "12\xe6\x9c\x88" "28\xe6\x97\xa5") == 0);
	for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		fm_dir_size_text(sizes[index], text, sizeof(text));
		check("ja size", strcmp(text, japanese_sizes[index]) == 0);
	}
}

/*
 * The menus and the titlebar: opened under English, then the language
 * changes and the same state is sent again in it.
 */
static void
test_menus(
	void)
{
	static struct fm_window window;
	static struct fm_menu menu;
	static struct fm_titlebar titlebar;
	static struct fm_menu_state menu_state;
	static struct fm_titlebar_state titlebar_state;
	int error;

	/* A window with a selection a text editor and the terminal open. */
	window.kui = (struct kl_window *)&window;
	menu_state.selection = 1;
	menu_state.opener_count = 2;
	(void)snprintf(menu_state.openers[0], sizeof(menu_state.openers[0]), "Text Editor");
	(void)snprintf(menu_state.openers[1], sizeof(menu_state.openers[1]), "Terminal (less)");
	titlebar_state.progress = 0;
	titlebar_state.part_count = 1;
	(void)snprintf(titlebar_state.parts[0], sizeof(titlebar_state.parts[0]), "Home");

	/* Opened in English. */
	test_language("en");
	error = fm_menu_open(&menu, &window, &menu_state);
	check("the menus open", error == 0);
	error = fm_titlebar_open(&titlebar, &window, &titlebar_state);
	check("the titlebar opens", error == 0);
	check("en menus", test_has(test_menu, test_menu_count, "New Folder"));
	check("en menus' openers", test_has(test_menu, test_menu_count, "Text Editor"));
	check("en controls", test_has(test_control, test_control_count, "Preview"));

	/* The language changes; the same state is sent again in the new words. */
	test_language("ja");
	fm_menu_language(&menu);
	fm_titlebar_language(&titlebar);
	test_menu_count = 0U;
	test_control_count = 0U;
	fm_menu_refresh(&menu, &menu_state);
	fm_titlebar_refresh(&titlebar, &titlebar_state);
	check_no_english("ja menus", test_menu, test_menu_count);
	check_no_english("ja titlebar", test_control, test_control_count);
}

/* The cards and questions over the window. */
static void
test_cards(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const char *folder,
	const char *language)
{
	static const unsigned helps[] = { FM_HELP_GUIDE, FM_HELP_SHORTCUTS, FM_HELP_ABOUT };
	static const unsigned dialogs[] = { FM_DIALOG_EMPTY_TRASH, FM_DIALOG_CLEAR_RECENTS, FM_DIALOG_DELETE };
	static char paths[1][FM_PATH_MAX];
	char *source[1];
	char scene[64];
	char path[FM_PATH_MAX];
	unsigned index;
	int japanese;
	int error;
	int descriptor;

	japanese = strcmp(language, "ja") == 0;

	/* The three Help cards. */
	for (index = 0; index < sizeof(helps) / sizeof(helps[0]); index++) {
		test_forget();
		app->help = FM_HELP_NONE;
		fm_help_open(app, helps[index]);
		app->hit_count = 0U;
		fm_help_draw(app, canvas);
		(void)snprintf(scene, sizeof(scene), "%s help %u", language, helps[index]);
		if (japanese != 0)
			check_no_english(scene, test_drawn, test_drawn_count);
	}
	app->help = FM_HELP_NONE;

	/* The questions, one after another; their buttons stay inside the card. */
	for (index = 0; index < sizeof(dialogs) / sizeof(dialogs[0]); index++) {
		app->dialog = dialogs[index];
		test_forget();
		app->hit_count = 0U;
		fm_overlay_draw(app, canvas);
		(void)snprintf(scene, sizeof(scene), "%s dialog %u", language, dialogs[index]);
		if (japanese != 0)
			check_no_english(scene, test_drawn, test_drawn_count);
		test_buttons(app, scene, (TEST_WIDTH - 400) / 2, (TEST_WIDTH + 400) / 2);
	}
	app->dialog = FM_DIALOG_NONE;

	/* A copy onto a name that is taken: the question of the collision. */
	(void)snprintf(paths[0], sizeof(paths[0]), "%s/home/notes.txt", folder);
	(void)snprintf(path, sizeof(path), "%s/notes.txt", app->home);
	descriptor = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
	check("the source is made", descriptor >= 0);
	(void)close(descriptor);
	source[0] = path;
	error = fm_action_transfer(app, FM_TASK_COPY, source, 1U, folder);
	check("the copy starts", error == 0);
	fm_actions_tick(app);
	check("the collision is asked", app->dialog == FM_DIALOG_COLLISION);
	test_forget();
	app->hit_count = 0U;
	fm_overlay_draw(app, canvas);
	(void)snprintf(scene, sizeof(scene), "%s collision", language);
	if (japanese != 0)
		check_no_english(scene, test_drawn, test_drawn_count);
	test_buttons(app, scene, (TEST_WIDTH - 520) / 2, (TEST_WIDTH + 520) / 2);
	fm_actions_release(app);
	app->dialog = FM_DIALOG_NONE;

	/* The information card of a file, with a way to open it. */
	app->info_open = 1;
	(void)fm_info_gather_path(&app->info, path, 1);
	app->info.opener_count = 1;
	(void)snprintf(app->info.openers[0].name, sizeof(app->info.openers[0].name), "Text Editor");
	test_forget();
	app->hit_count = 0U;
	fm_info_draw(app, canvas);
	(void)snprintf(scene, sizeof(scene), "%s information", language);
	if (japanese != 0)
		check_no_english(scene, test_drawn, test_drawn_count);
	fm_info_close(app);
}

/* The headings of the trash, of the recent files and of a search, and the status pill. */
static void
test_titles(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const char *language)
{
	static const enum fm_location_kind kinds[] = { FM_LOCATION_TRASH, FM_LOCATION_RECENTS, FM_LOCATION_SEARCH };
	struct fm_location location;
	struct kl_rect area;
	char scene[64];
	unsigned index;

	/* The window's content as narrow as the headings' buttons must allow. */
	area.x = 0;
	area.y = 0;
	area.width = 480;
	area.height = 600;
	for (index = 0; index < sizeof(kinds) / sizeof(kinds[0]); index++) {
		memset(&location, 0, sizeof(location));
		location.kind = kinds[index];
		fm_ui_go(app, &location);
		test_forget();
		app->hit_count = 0U;
		fm_grid_draw(app, canvas, &area);
		(void)snprintf(scene, sizeof(scene), "%s heading %u", language, (unsigned)kinds[index]);
		if (strcmp(language, "ja") == 0)
			check_no_english(scene, test_drawn, test_drawn_count);
		test_buttons(app, scene, area.x, area.x + area.width);
	}

	/* A short message in the status pill, drawn in the language. */
	fm_ui_message(app, "Nothing to paste");
	test_forget();
	app->hit_count = 0U;
	fm_grid_draw(app, canvas, &area);
	(void)snprintf(scene, sizeof(scene), "%s status", language);
	if (strcmp(language, "ja") == 0)
		check_no_english(scene, test_drawn, test_drawn_count);
	app->message[0] = '\0';
}

/* Checks that the buttons of the last frame stay between two edges and do not overlap. */
static void
test_buttons(
	struct fm_app *app,
	const char *scene,
	int left,
	int right)
{
	char name[128];
	const struct kl_rect *one;
	const struct kl_rect *other;
	int first;
	int second;

	for (first = 0; first < app->hit_count; first++) {
		if (app->hits[first].kind != FM_HIT_BUTTON && app->hits[first].kind != FM_HIT_SCOPE)
			continue;
		one = &app->hits[first].rect;
		(void)snprintf(name, sizeof(name), "%s button %d inside", scene, app->hits[first].index);
		check(name, one->x >= left && one->x + one->width <= right);
		for (second = first + 1; second < app->hit_count; second++) {
			if (app->hits[second].kind != app->hits[first].kind)
				continue;
			other = &app->hits[second].rect;
			if (other->y != one->y)
				continue;
			(void)snprintf(name, sizeof(name), "%s buttons %d and %d apart", scene, app->hits[first].index, app->hits[second].index);
			check(name, one->x + one->width <= other->x || other->x + other->width <= one->x);
		}
	}
}

/* Records a drawn run of text and draws it. */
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
	test_record(string, length);
	return __real_kl_text_draw(text, canvas, x, baseline, string, length, pixels, bold, color);
}

/* Records a drawn fitted text and draws it. */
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
	test_record(string, strlen(string));
	return __real_kl_text_draw_fit(text, canvas, x, baseline, string, pixels, bold, width, color);
}

/* The menus given to the compositor are recorded. */
int
kl_window_set_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count)
{
	size_t index;

	UNUSED_PARAMETER(window);

	/* A separator has no label. */
	test_menu_count = 0U;
	for (index = 0; index < count && test_menu_count < TEST_DRAWN; index++) {
		if (entries[index].label == NULL || entries[index].label[0] == '\0')
			continue;
		(void)snprintf(test_menu[test_menu_count], TEST_TEXT, "%s", entries[index].label);
		test_menu_count++;
	}

	/* Taken. */
	return 0;
}

/* The titlebar's controls are recorded. */
int
kl_window_set_controls(
	struct kl_window *window,
	const struct kl_control_entry *entries,
	size_t count)
{
	size_t index;

	UNUSED_PARAMETER(window);

	/* Each control's label. */
	test_control_count = 0U;
	for (index = 0; index < count && test_control_count < 32U; index++) {
		(void)snprintf(test_control[test_control_count], TEST_TEXT, "%s", entries[index].label);
		test_control_count++;
	}

	/* Taken. */
	return 0;
}

/* The texts of the fields are recorded with the controls' labels. */
int
kl_window_set_control_text(
	struct kl_window *window,
	uint32_t id,
	const char *text,
	const char *placeholder)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(text);

	if (placeholder != NULL && test_control_count < 32U) {
		(void)snprintf(test_control[test_control_count], TEST_TEXT, "%s", placeholder);
		test_control_count++;
	}

	/* Taken. */
	return 0;
}

/* The rest of the window's calls take what they are given. */
int
kl_window_set_control_parts(
	struct kl_window *window,
	uint32_t id,
	const char *const *parts,
	size_t count)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(parts);
	UNUSED_PARAMETER(count);
	return 0;
}

int
kl_window_set_control_value(
	struct kl_window *window,
	uint32_t id,
	unsigned value)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(value);
	return 0;
}

int
kl_window_set_control_suggestions(
	struct kl_window *window,
	uint32_t id,
	const char *const *labels,
	const char *const *texts,
	size_t count)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(labels);
	UNUSED_PARAMETER(texts);
	UNUSED_PARAMETER(count);
	return 0;
}

int
kl_window_focus_control_mode(
	struct kl_window *window,
	uint32_t id,
	unsigned mode)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(mode);
	return 0;
}

int
kl_window_set_action_state(
	struct kl_window *window,
	uint32_t action,
	unsigned state)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(action);
	UNUSED_PARAMETER(state);
	return 0;
}

int
kl_window_popup_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count,
	int x,
	int y)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(entries);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(x);
	UNUSED_PARAMETER(y);
	return 0;
}

const char *
kl_window_control_text(
	const struct kl_window *window,
	const struct kl_window_event *input)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(input);
	return NULL;
}

/* The settings and the appearance are the defaults. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	UNUSED_PARAMETER(appearance);
	return KL_APPEARANCE_LIGHT;
}

struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *app)
{
	UNUSED_PARAMETER(display);
	UNUSED_PARAMETER(app);
	return NULL;
}

void
kl_settings_close(
	struct kl_settings *settings)
{
	UNUSED_PARAMETER(settings);
}

int
kl_settings_get_int(
	const struct kl_settings *settings,
	const char *key,
	int fallback)
{
	UNUSED_PARAMETER(settings);
	UNUSED_PARAMETER(key);
	return fallback;
}

int
kl_settings_set_int(
	struct kl_settings *settings,
	const char *key,
	int value,
	uint32_t *request)
{
	UNUSED_PARAMETER(settings);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(value);
	UNUSED_PARAMETER(request);
	return ENOTSUP;
}

int
kl_settings_reset(
	struct kl_settings *settings,
	const char *key,
	uint32_t *request)
{
	UNUSED_PARAMETER(settings);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(request);
	return ENOTSUP;
}

int
kl_recent_add(
	const char *path,
	const char *application)
{
	UNUSED_PARAMETER(path);
	UNUSED_PARAMETER(application);
	return 0;
}

int
kl_recent_list(
	struct kl_recent_item *items,
	size_t capacity,
	size_t *count)
{
	UNUSED_PARAMETER(items);
	UNUSED_PARAMETER(capacity);
	*count = 0U;
	return 0;
}

int
kl_recent_clear(
	void)
{
	return 0;
}

int
kl_recent_keep(
	int *keep)
{
	*keep = 0;
	return 0;
}

/* The checksum is not computed here. */
void
SHA256Init(
	SHA2_CTX *context)
{
	UNUSED_PARAMETER(context);
}

void
SHA256Update(
	SHA2_CTX *context,
	const uint8_t *data,
	size_t length)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(length);
}

void
SHA256Final(
	uint8_t digest[SHA256_DIGEST_LENGTH],
	SHA2_CTX *context)
{
	UNUSED_PARAMETER(context);
	memset(digest, 0, SHA256_DIGEST_LENGTH);
}

/* The window, the applications, the archives, the pictures and the desktop are not here. */
void
fm_window_action(
	struct fm_window *window,
	uint32_t action)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(action);
}

int
fm_window_pixel(
	const struct fm_window *window,
	int units)
{
	UNUSED_PARAMETER(window);
	return units;
}

int
fm_apps_for(
	const char *path,
	const struct fm_mime *mime,
	mode_t mode,
	struct ow_way *openers,
	int capacity)
{
	UNUSED_PARAMETER(path);
	UNUSED_PARAMETER(mime);
	UNUSED_PARAMETER(mode);
	UNUSED_PARAMETER(openers);
	UNUSED_PARAMETER(capacity);
	return 0;
}

int
fm_apps_launch(
	const struct ow_way *opener,
	const char *path)
{
	UNUSED_PARAMETER(opener);
	UNUSED_PARAMETER(path);
	return ENOTSUP;
}

int
fm_apps_is_quicklook(
	const struct ow_way *opener)
{
	UNUSED_PARAMETER(opener);
	return 0;
}

int
fm_apps_is_extract(
	const struct ow_way *opener)
{
	UNUSED_PARAMETER(opener);
	return 0;
}

int
fm_apps_set_default(
	const char *type,
	const struct ow_way *opener)
{
	UNUSED_PARAMETER(type);
	UNUSED_PARAMETER(opener);
	return ENOTSUP;
}

int
fm_apps_clear_default(
	const char *type)
{
	UNUSED_PARAMETER(type);
	return ENOTSUP;
}

int
fm_apps_has_default(
	const char *type)
{
	UNUSED_PARAMETER(type);
	return 0;
}

size_t
fm_extract_suffix(
	const char *name)
{
	UNUSED_PARAMETER(name);
	return 0U;
}

int
fm_extract_is_archive(
	const char *path)
{
	UNUSED_PARAMETER(path);
	return 0;
}

void
fm_extract_add(
	struct fm_app *app,
	const char *path)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(path);
}

int
fm_extract_tick(
	struct fm_app *app)
{
	UNUSED_PARAMETER(app);
	return 0;
}

void
fm_extract_cancel(
	struct fm_app *app)
{
	UNUSED_PARAMETER(app);
}

void
fm_extract_close(
	struct fm_app *app)
{
	UNUSED_PARAMETER(app);
}

int
fm_extract_text(
	const struct fm_app *app,
	char *text,
	size_t size)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(text);
	UNUSED_PARAMETER(size);
	return 0;
}

void
fm_desktop_set_wallpaper(
	const char *path)
{
	UNUSED_PARAMETER(path);
}

void
fm_desktop_rename_end(
	struct fm_app *app,
	int commit)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(commit);
}

int
fm_desktop_can_change_wallpaper(
	void)
{
	return 0;
}

const struct kl_image *
fm_thumb_get(
	struct fm_app *app,
	const char *path,
	time_t modified)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(path);
	UNUSED_PARAMETER(modified);
	return NULL;
}

int
fm_thumb_kind(
	const struct fm_entry *entry)
{
	UNUSED_PARAMETER(entry);
	return 0;
}

int
fm_thumb_tick(
	struct fm_app *app)
{
	UNUSED_PARAMETER(app);
	return 0;
}

int
fm_thumb_busy(
	void)
{
	return 0;
}

int
fm_thumb_maker_free(
	void)
{
	return 1;
}

void
fm_thumb_release(
	struct fm_app *app)
{
	UNUSED_PARAMETER(app);
}

int
fm_picture_begin(
	unsigned which,
	const char *path,
	int width,
	int height)
{
	UNUSED_PARAMETER(which);
	UNUSED_PARAMETER(path);
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);
	return ENOTSUP;
}

int
fm_picture_follow(
	unsigned which,
	struct kl_image *image,
	int *error)
{
	UNUSED_PARAMETER(which);
	UNUSED_PARAMETER(image);
	UNUSED_PARAMETER(error);
	return 0;
}

void
fm_picture_cancel(
	unsigned which)
{
	UNUSED_PARAMETER(which);
}

int
fm_picture_busy(
	void)
{
	return 0;
}

void
fm_image_fit(
	int width,
	int height,
	int box_width,
	int box_height,
	int *fit_width,
	int *fit_height)
{
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);
	*fit_width = box_width;
	*fit_height = box_height;
}

void
fm_peek_read(
	struct fm_peek *peek,
	const struct fm_entry *entry)
{
	UNUSED_PARAMETER(peek);
	UNUSED_PARAMETER(entry);
}

void
fm_peek_read_entry(
	struct fm_peek *peek,
	const struct fm_entry *entry,
	int sniff)
{
	UNUSED_PARAMETER(peek);
	UNUSED_PARAMETER(entry);
	UNUSED_PARAMETER(sniff);
}

void
fm_peek_picture(
	struct fm_peek *peek,
	int side)
{
	UNUSED_PARAMETER(peek);
	UNUSED_PARAMETER(side);
}

int
fm_peek_tick(
	struct fm_peek *peek)
{
	UNUSED_PARAMETER(peek);
	return 0;
}

void
fm_peek_release(
	struct fm_peek *peek)
{
	UNUSED_PARAMETER(peek);
}
