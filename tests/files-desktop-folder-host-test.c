/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Files following the desktop folder while it runs: what the desktop draws
 * and does while an online account's folder cannot be shown, the change to
 * the folder once it can, the card's button back to this computer's
 * desktop, what waits for a name or a drag to end, and the sidebar of a
 * normal window.  The cloud storage folders are a table this test sets, the
 * user's directories' file is written as Settings writes it, and the words
 * drawn are recorded.  The other stand-ins for the compositor and the
 * settings are those of files-async-host-test.c, built into this program
 * without its main and with its records of words renamed.
 *
 *   test FONT WORKDIR
 */

#include "files.h"

#include "userland/desktop/user-dirs-write.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The desktop's size. */
#define TEST_WIDTH	1280
#define TEST_HEIGHT	766

/* The evdev codes the desktop is given. */
#define TEST_KEY_ENTER	28U
#define TEST_KEY_A	30U
#define TEST_KEY_V	47U
#define TEST_KEY_N	49U
#define TEST_KEY_DELETE	111U

/* The words recorded of one frame. */
#define TEST_WORDS	256
#define TEST_WORD	512

/* The user's directories' file of this computer. */
#define TEST_USUAL	"XDG_DESKTOP_DIR=\"$HOME/Desktop\"\nXDG_DOWNLOAD_DIR=\"$HOME/Downloads\"\n"

int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);

static void check(const char *name, int condition);
static void path_of(char *path, size_t size, const char *rest);
static void make_folder(const char *rest);
static void make_file(const char *rest, const char *text);
static int file_is(const char *rest, const char *text);
static int entries_of(const char *rest);
static void write_dirs(const char *text);
static void write_account(const char *account, const char *folder);
static void table_clear(void);
static void table_add(const char *account, const char *folder);
static void start(struct fm_app *app, int desktop, int begin);
static void stop(struct fm_app *app);
static void advance(struct fm_app *app, uint64_t milliseconds);
static void settle(struct fm_app *app);
static void look(struct fm_app *app);
static void draw(struct fm_app *app);
static int drawn(const char *words);
static int shows(const struct fm_app *app, const char *name);
static int place_of(const struct fm_app *app, const char *name, int column, int row);
static void key(struct fm_app *app, uint32_t code, uint32_t modifiers);
static void button(struct fm_app *app, uint32_t which, int pressed, int x, int y);
static void action(struct fm_app *app, unsigned chosen);
static void drop(struct fm_app *app, unsigned type, int x, int y);
static void press_card(struct fm_app *app);
static void check_unchanged(void);
static void check_waiting(void);
static void check_button(void);
static void check_mount_top(void);
static void check_gates(void);
static void check_refused(void);
static void check_window(void);
static void check_explicit(void);

static const char *test_home;
static struct kl_text test_text;
static struct kl_canvas test_canvas;
static uint32_t *test_pixels;
static uint64_t test_now = 1000000U;

/* The words drawn since draw began. */
static char test_words[TEST_WORDS][TEST_WORD];
static unsigned test_word_count;

/* The cloud storage folders the daemon tells of. */
static struct fm_cloud_place test_table[4];
static size_t test_table_count;

/* The time the next written file is said to have, so that every writing is a change. */
static time_t test_stamp = 1000000000;

static unsigned test_checks;
static unsigned test_failures;

/*
 * Runs each case in a home of the test's own.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The home, and the settings under it. */
	if (argc < 3) {
		fprintf(stderr, "usage: %s font workdir\n", argv[0]);
		return 2;
	}
	test_home = argv[2];
	(void)setenv("HOME", test_home, 1);
	(void)unsetenv("XDG_CONFIG_HOME");
	(void)unsetenv("XDG_DATA_HOME");

	/* This computer's desktop, an account's folder under Cloud, and the saved places of both. */
	make_folder("Desktop");
	make_folder("Downloads");
	make_folder("Other");
	make_folder("Cloud");
	make_folder("Cloud/OneDrive");
	make_folder("Cloud/OneDrive/Desk");
	make_folder("Cloud/Google");
	make_folder(".config");
	make_folder(".config/keiland");
	make_file("Desktop/local-0.txt", "");
	make_file("Desktop/local-1.txt", "");
	make_file("Other/other.txt", "");
	make_file("Cloud/OneDrive/Desk/cloud-a.txt", "");
	make_file("Cloud/OneDrive/Desk/cloud-b.txt", "");
	make_file(".config/keiland/desktop-layout", "local-1.txt\t3\t2\n");
	make_file(".config/keiland/desktop-layout-acc", "cloud-b.txt\t2\t1\n");
	make_file(".config/keiland/desktop-layout-top", "drive.txt\t4\t1\n");

	/* The text and the canvas. */
	error = kl_text_open(&test_text, argv[1], NULL);
	if (error != 0)
		return 2;
	fm_palette_set();
	test_pixels = calloc((size_t)TEST_WIDTH * TEST_HEIGHT, sizeof(*test_pixels));
	if (test_pixels == NULL)
		return 2;
	error = kl_canvas_init(&test_canvas, test_pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0)
		return 2;

	/* Each case. */
	check_unchanged();
	check_waiting();
	check_button();
	check_mount_top();
	check_gates();
	check_refused();
	check_window();
	check_explicit();

	/* All is released. */
	kl_canvas_release(&test_canvas);
	free(test_pixels);
	kl_text_close(&test_text);

	/* The result. */
	if (test_failures != 0U) {
		printf("files-desktop-folder: FAIL (%u)\n", test_failures);
		return 1;
	}
	printf("files-desktop-folder: PASS (%u checks)\n", test_checks);
	return 0;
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
	if (test_word_count < TEST_WORDS) {
		(void)snprintf(test_words[test_word_count], TEST_WORD, "%.*s", (int)length, string);
		test_word_count++;
	}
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
	if (test_word_count < TEST_WORDS) {
		(void)snprintf(test_words[test_word_count], TEST_WORD, "%s", string);
		test_word_count++;
	}
	return __real_kl_text_draw_fit(text, canvas, x, baseline, string, pixels, bold, width, color);
}

/* The daemon's cloud storage folders: the test's table. */
size_t
fm_cloud_places(
	const struct fm_app *app,
	struct fm_cloud_place *places,
	size_t capacity)
{
	size_t count;

	(void)app;

	count = test_table_count;
	if (places == NULL || capacity == 0U)
		return count;
	if (count > capacity)
		count = capacity;
	memcpy(places, test_table, count * sizeof(places[0]));
	return count;
}

/* Counts one check and tells a failed one. */
static void
check(
	const char *name,
	int condition)
{
	test_checks++;
	if (condition)
		return;
	test_failures++;
	printf("FAIL %s\n", name);
}

/* Writes a path under the home. */
static void
path_of(
	char *path,
	size_t size,
	const char *rest)
{
	(void)snprintf(path, size, "%s/%s", test_home, rest);
}

/* Makes a folder under the home (one there already is kept). */
static void
make_folder(
	const char *rest)
{
	char path[FM_PATH_MAX];

	path_of(path, sizeof(path), rest);
	(void)mkdir(path, 0755);
}

/* Makes a file under the home. */
static void
make_file(
	const char *rest,
	const char *text)
{
	char path[FM_PATH_MAX];
	FILE *file;

	path_of(path, sizeof(path), rest);
	file = fopen(path, "w");
	if (file == NULL) {
		fprintf(stderr, "cannot write %s\n", path);
		exit(2);
	}
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Tells whether a file under the home holds exactly a text. */
static int
file_is(
	const char *rest,
	const char *text)
{
	char path[FM_PATH_MAX];
	char held[4096];
	FILE *file;
	size_t length;

	path_of(path, sizeof(path), rest);
	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	length = fread(held, 1U, sizeof(held) - 1U, file);
	(void)fclose(file);
	held[length] = '\0';
	return strcmp(held, text) == 0;
}

/* Counts the entries of a folder under the home. */
static int
entries_of(
	const char *rest)
{
	char path[FM_PATH_MAX];
	struct dirent *entry;
	DIR *directory;
	int count;

	path_of(path, sizeof(path), rest);
	directory = opendir(path);
	if (directory == NULL)
		return -1;
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		count++;
	}
	(void)closedir(directory);
	return count;
}

/* Writes the user's directories' file: a new file renamed over the old one, with a time of its own. */
static void
write_dirs(
	const char *text)
{
	struct timespec times[2];
	char path[FM_PATH_MAX];
	char made[FM_PATH_MAX];

	make_file(".config/user-dirs.new", text);
	path_of(made, sizeof(made), ".config/user-dirs.new");
	path_of(path, sizeof(path), ".config/user-dirs.dirs");
	test_stamp += 10;
	memset(times, 0, sizeof(times));
	times[0].tv_sec = test_stamp;
	times[1].tv_sec = test_stamp;
	(void)utimensat(AT_FDCWD, made, times, 0);
	(void)rename(made, path);
}

/* Writes the file with an account's folder on. */
static void
write_account(
	const char *account,
	const char *folder)
{
	char text[2048];

	(void)snprintf(text, sizeof(text),
		"XDG_DESKTOP_DIR=\"%s/%s\"\nXDG_DOWNLOAD_DIR=\"$HOME/Downloads\"\nKEILAND_DESKTOP_ACCOUNT=\"%s\"\nKEILAND_DESKTOP_LOCAL=\"$HOME/Desktop\"\n",
		test_home, folder, account);
	write_dirs(text);
}

/* The daemon tells of no folder. */
static void
table_clear(void)
{
	test_table_count = 0U;
}

/* The daemon tells of one more folder of an account. */
static void
table_add(
	const char *account,
	const char *folder)
{
	struct fm_cloud_place *place;

	place = &test_table[test_table_count];
	memset(place, 0, sizeof(*place));
	(void)snprintf(place->account, sizeof(place->account), "%s", account);
	(void)snprintf(place->service, sizeof(place->service), "%s", "service");
	path_of(place->path, sizeof(place->path), folder);
	test_table_count++;
}

/* Starts Files as main.c does: on the desktop with the folder of now, following it when begin is set. */
static void
start(
	struct fm_app *app,
	int desktop,
	int begin)
{
	char folder[FM_PATH_MAX];
	int error;

	error = user_dirs_desktop(test_home, folder, sizeof(folder));
	if (error != 0)
		exit(2);
	memset(app, 0, sizeof(*app));
	app->now = test_now;
	error = fm_app_init(app, &test_text, folder);
	if (error != 0)
		exit(2);
	app->desktop = desktop;
	if (desktop && begin)
		fm_desktop_folder_begin(app);
	settle(app);
	draw(app);
}

/* Lets the app go. */
static void
stop(
	struct fm_app *app)
{
	fm_desktop_release(&app->desk);
	fm_app_release(app);
}

/* Lets some time pass, in one step. */
static void
advance(
	struct fm_app *app,
	uint64_t milliseconds)
{
	test_now += milliseconds;
	fm_ui_tick(app, test_now);
}

/* Waits for the readings under way, moving the time a little. */
static void
settle(
	struct fm_app *app)
{
	struct fm_tab *tab;
	int round;

	for (round = 0; round < 500; round++) {
		advance(app, 1U);
		tab = fm_ui_tab(app);
		if (tab->reading == NULL && tab->check == NULL)
			break;
		usleep(5000);
	}
}

/* Lets the two-second check come: the check of the folder under way ends first, as it does between real ticks. */
static void
look(
	struct fm_app *app)
{
	settle(app);
	advance(app, 2100U);
}

/* Draws a frame of the desktop, recording its words. */
static void
draw(
	struct fm_app *app)
{
	test_word_count = 0U;
	if (app->desktop)
		fm_desktop_draw(app, &test_canvas);
}

/* Tells whether the last frame drew words holding these. */
static int
drawn(
	const char *words)
{
	unsigned index;

	for (index = 0; index < test_word_count; index++) {
		if (strstr(test_words[index], words) != NULL)
			return 1;
	}
	return 0;
}

/* Tells whether the shown folder lists an item. */
static int
shows(
	const struct fm_app *app,
	const char *name)
{
	const struct fm_tab *tab;
	size_t index;

	tab = app->tabs[app->tab_index];
	for (index = 0; index < tab->listing.count; index++) {
		if (strcmp(tab->listing.entries[index].name, name) == 0)
			return 1;
	}
	return 0;
}

/* Tells whether an item is laid out in a cell. */
static int
place_of(
	const struct fm_app *app,
	const char *name,
	int column,
	int row)
{
	const struct fm_tab *tab;
	size_t index;

	tab = app->tabs[app->tab_index];
	for (index = 0; index < tab->listing.count && index < app->desk.place_count; index++) {
		if (strcmp(tab->listing.entries[index].name, name) == 0)
			return app->desk.places[index].column == column && app->desk.places[index].row == row;
	}
	return 0;
}

/* Gives the desktop a key's press. */
static void
key(
	struct fm_app *app,
	uint32_t code,
	uint32_t modifiers)
{
	struct fm_event event;

	memset(&event, 0, sizeof(event));
	event.type = FM_EVENT_KEY;
	event.key = code;
	event.pressed = 1;
	event.modifiers = modifiers;
	event.time = test_now;
	fm_desktop_event(app, &event);
}

/* Presses or releases a button at a place. */
static void
button(
	struct fm_app *app,
	uint32_t which,
	int pressed,
	int x,
	int y)
{
	struct fm_event event;

	memset(&event, 0, sizeof(event));
	event.type = FM_EVENT_BUTTON;
	event.button = which;
	event.pressed = pressed;
	event.x = x;
	event.y = y;
	event.time = test_now;
	fm_desktop_event(app, &event);
}

/* Chooses an item of a context menu. */
static void
action(
	struct fm_app *app,
	unsigned chosen)
{
	struct fm_event event;

	memset(&event, 0, sizeof(event));
	event.type = FM_EVENT_ACTION;
	event.action = chosen;
	event.time = test_now;
	fm_desktop_event(app, &event);
}

/* Gives the desktop a step of a drag of files over it. */
static void
drop(
	struct fm_app *app,
	unsigned type,
	int x,
	int y)
{
	struct fm_event event;

	memset(&event, 0, sizeof(event));
	event.type = type;
	event.x = x;
	event.y = y;
	event.time = test_now;
	fm_desktop_event(app, &event);
}

/* Presses and releases the card's button. */
static void
press_card(
	struct fm_app *app)
{
	int x;
	int y;

	x = app->desk.local_button.x + app->desk.local_button.width / 2;
	y = app->desk.local_button.y + app->desk.local_button.height / 2;
	button(app, FM_BUTTON_LEFT, 1, x, y);
	test_now += 40U;
	button(app, FM_BUTTON_LEFT, 0, x, y);
}

/* Without an account's line, following changes nothing drawn, and the user's own change of folder is followed. */
static void
check_unchanged(void)
{
	static struct fm_app app;
	static struct fm_app before;
	uint32_t *kept;
	size_t size;
	int same;

	write_dirs(TEST_USUAL);
	table_clear();
	size = (size_t)TEST_WIDTH * TEST_HEIGHT * sizeof(*kept);
	kept = malloc(size);
	if (kept == NULL)
		exit(2);

	/* The same frame with following begun and without. */
	start(&before, 1, 0);
	memcpy(kept, test_pixels, size);
	stop(&before);
	start(&app, 1, 1);
	same = memcmp(kept, test_pixels, size);
	check("no account: the frame is as without following", same == 0);
	check("no account: this computer's items", shows(&app, "local-0.txt") && !app.desk.waiting);
	check("no account: the saved place", place_of(&app, "local-1.txt", 3, 2));
	look(&app);
	settle(&app);
	draw(&app);
	check("no account: nothing waits", !app.desk.waiting && !drawn("Getting") && fm_desktop_folder_due(&app) == UINT64_MAX);

	/* The user names another folder of this computer. */
	write_dirs("XDG_DESKTOP_DIR=\"$HOME/Other\"\n");
	look(&app);
	settle(&app);
	draw(&app);
	check("own folder: followed", shows(&app, "other.txt") && !shows(&app, "local-0.txt") && !app.desk.waiting);

	stop(&app);
	free(kept);
}

/* An account's folder that cannot be shown: nothing, the words, the card; then its items; the daemon going and coming. */
static void
check_waiting(void)
{
	static struct fm_app app;
	uint32_t *kept;
	struct kl_rect part;
	size_t size;
	int outside;
	int differs;
	int round;
	int x;
	int y;

	write_dirs(TEST_USUAL);
	table_clear();
	size = (size_t)TEST_WIDTH * TEST_HEIGHT * sizeof(*kept);
	kept = malloc(size);
	if (kept == NULL)
		exit(2);
	start(&app, 1, 1);
	check("waiting: starts on this computer", shows(&app, "local-0.txt"));
	make_file(".local/share/files/recent-folders", "");

	/* Turned on while the daemon tells of nothing. */
	write_account("acc", "Cloud/OneDrive/Desk");
	look(&app);
	check("waiting: waits", app.desk.waiting && fm_ui_tab(&app)->listing.count == 0U);
	advance(&app, 500U);
	draw(&app);
	check("waiting 0.5 s: nothing drawn", test_word_count == 0U && app.desk.chip.width == 0 && app.desk.local_button.width == 0);
	check("waiting 0.5 s: something is due, not now", fm_ui_due(&app, test_now) > 0);

	/* The words, with their mark. */
	advance(&app, 1000U);
	draw(&app);
	check("waiting 1.5 s: the words", drawn("Getting the OneDrive desktop ready..."));
	check("waiting 1.5 s: a chip, no card", app.desk.chip.width > 0 && app.desk.local_button.width == 0);
	check("waiting 1.5 s: in the middle", abs(app.desk.chip.x + app.desk.chip.width / 2 - TEST_WIDTH / 2) <= 1 && abs(app.desk.chip.y + app.desk.chip.height / 2 - TEST_HEIGHT / 2) <= 1);
	check("waiting 1.5 s: a turn is due, not now", fm_ui_due(&app, test_now) > 0 && fm_ui_due(&app, test_now) <= 100);

	/* A turn of the mark draws the chip's part alone. */
	memcpy(kept, test_pixels, size);
	advance(&app, 130U);
	check("turn: a frame is asked for", app.damage_pending != 0 && app.dirty == 0);
	draw(&app);
	part = app.frame_part;
	check("turn: drawn by a part", app.frame_partial && part.width > 0 && part.width < TEST_WIDTH / 2 && part.height < 100);
	check("turn: the words are drawn again", drawn("Getting the OneDrive desktop ready..."));
	outside = 0;
	differs = 0;
	for (y = 0; y < TEST_HEIGHT; y++) {
		for (x = 0; x < TEST_WIDTH; x++) {
			if (test_pixels[y * TEST_WIDTH + x] == kept[y * TEST_WIDTH + x])
				continue;
			differs++;
			if (x < part.x || x >= part.x + part.width || y < part.y || y >= part.y + part.height)
				outside++;
		}
	}
	check("turn: the mark moved, and nothing outside the part", differs > 0 && outside == 0);
	check("turn: the frame is taken", app.damage_pending == 0);

	/* Enter before the card does nothing. */
	key(&app, TEST_KEY_ENTER, 0U);
	check("Enter before the card: the account stays", app.desk.waiting && strcmp(app.desk.account, "acc") == 0);

	/* The card. */
	advance(&app, 20000U);
	draw(&app);
	check("waiting 21 s: the title", drawn("The OneDrive desktop cannot be shown"));
	check("waiting 21 s: the detail", drawn("Your files are still in OneDrive."));
	check("waiting 21 s: the button", drawn("Use the Desktop on This Computer") && app.desk.local_button.width > 0 && app.desk.chip.width == 0);
	check("waiting 21 s: no words of the chip", !drawn("Getting the"));

	/* Nothing turns under the card. */
	check("card: nothing timed of the waiting", fm_desktop_folder_due(&app) == UINT64_MAX);
	app.damage_pending = 0;
	for (round = 0; round < 5; round++)
		advance(&app, 110U);
	check("card: no turn asked for", app.damage_pending == 0);
	check("card: something else due, not now", fm_ui_due(&app, test_now) != 0);

	/* The account's folder comes. */
	table_add("other", "Cloud/OneDrive");
	advance(&app, 100U);
	check("another account's folder is not it", app.desk.waiting);
	table_add("acc", "Cloud/OneDrive");
	advance(&app, 100U);
	check("mounted: no longer waiting", !app.desk.waiting);
	settle(&app);
	draw(&app);
	check("mounted: the account's items", shows(&app, "cloud-a.txt") && shows(&app, "cloud-b.txt") && !shows(&app, "local-0.txt"));
	check("mounted: the account's place", place_of(&app, "cloud-b.txt", 2, 1));
	check("mounted: nothing timed of the waiting", fm_desktop_folder_due(&app) == UINT64_MAX);
	app.damage_pending = 0;
	for (round = 0; round < 5; round++)
		advance(&app, 110U);
	check("mounted: the mark's turns have stopped", app.damage_pending == 0);

	/* The daemon goes and comes, twice. */
	for (round = 0; round < 2; round++) {
		table_clear();
		advance(&app, 100U);
		draw(&app);
		check("gone: waits again", app.desk.waiting && fm_ui_tab(&app)->listing.count == 0U);
		look(&app);
		draw(&app);
		check("gone: the words again", drawn("Getting the OneDrive desktop ready..."));
		advance(&app, 130U);
		check("gone: a turn asked for", app.damage_pending != 0);
		table_add("acc", "Cloud/OneDrive");
		advance(&app, 100U);
		settle(&app);
		draw(&app);
		check("back: a turn asked for before it came is not drawn again and again", app.damage_pending == 0);
		check("back: the account's place", !app.desk.waiting && place_of(&app, "cloud-b.txt", 2, 1));
	}
	check("the account's places are as saved", file_is(".config/keiland/desktop-layout-acc", "cloud-b.txt\t2\t1\n"));
	check("this computer's places are as saved", file_is(".config/keiland/desktop-layout", "local-1.txt\t3\t2\n"));
	check("the folders gone to are not kept as recent ones", file_is(".local/share/files/recent-folders", ""));

	stop(&app);
	free(kept);
}

/* The card's button, and Enter on the card, go back to this computer's desktop. */
static void
check_button(void)
{
	static struct fm_app app;

	/* Started with the account on: waiting from the start. */
	write_account("acc", "Cloud/OneDrive/Desk");
	table_clear();
	start(&app, 1, 1);
	check("button: waits from the start", app.desk.waiting && fm_ui_tab(&app)->listing.count == 0U);
	advance(&app, 1500U);
	draw(&app);
	check("button: the words first, from the start", drawn("Getting the OneDrive desktop ready...") && app.desk.local_button.width == 0);
	advance(&app, 21000U);
	draw(&app);
	press_card(&app);
	check("button: the file is this computer's again", file_is(".config/user-dirs.dirs", TEST_USUAL));
	check("button: no longer waiting, no account", !app.desk.waiting && app.desk.account[0] == '\0');
	settle(&app);
	draw(&app);
	check("button: this computer's items and place", shows(&app, "local-0.txt") && place_of(&app, "local-1.txt", 3, 2));
	look(&app);
	check("button: stays", !app.desk.waiting && shows(&app, "local-0.txt"));

	/* Enter on the card. */
	write_account("acc", "Cloud/OneDrive/Desk");
	look(&app);
	advance(&app, 21000U);
	draw(&app);
	check("enter: the card", app.desk.local_button.width > 0);
	key(&app, TEST_KEY_ENTER, 0U);
	check("enter: the file is this computer's again", file_is(".config/user-dirs.dirs", TEST_USUAL) && !app.desk.waiting);
	settle(&app);
	draw(&app);
	check("enter: this computer's places are as saved", file_is(".config/keiland/desktop-layout", "local-1.txt\t3\t2\n"));

	stop(&app);
}

/* The folder chosen is the top of the account's folder: its empty mount point is not read, and its places stay. */
static void
check_mount_top(void)
{
	static struct fm_app app;

	write_account("top", "Cloud/Google");
	table_clear();
	start(&app, 1, 1);
	look(&app);
	draw(&app);
	check("mount top: waits on the empty mount point", app.desk.waiting && drawn("Getting the Google desktop ready..."));
	check("mount top: its places are kept", file_is(".config/keiland/desktop-layout-top", "drive.txt\t4\t1\n"));
	make_file("Cloud/Google/drive.txt", "");
	table_add("top", "Cloud/Google");
	advance(&app, 100U);
	settle(&app);
	draw(&app);
	check("mount top: the item at its place", !app.desk.waiting && place_of(&app, "drive.txt", 4, 1));
	check("mount top: its file is as before", file_is(".config/keiland/desktop-layout-top", "drive.txt\t4\t1\n"));

	stop(&app);
}

/* A name being changed, a band, a drop and a menu's choice hold the change; a copy under way does not. */
static void
check_gates(void)
{
	static struct fm_app app;
	char path[FM_PATH_MAX];
	char destination[FM_PATH_MAX];
	char *paths[1];
	int error;

	write_dirs(TEST_USUAL);
	table_clear();
	table_add("acc", "Cloud/OneDrive");
	start(&app, 1, 1);

	/* A name being changed. */
	app.focus = FM_FOCUS_RENAME;
	write_account("acc", "Cloud/OneDrive/Desk");
	look(&app);
	check("rename: holds the folder", shows(&app, "local-0.txt") && app.desk.account[0] == '\0');
	app.focus = FM_FOCUS_CONTENT;
	advance(&app, 10U);
	settle(&app);
	check("rename ended: changes at the next tick", shows(&app, "cloud-a.txt") && strcmp(app.desk.account, "acc") == 0);

	/* A band, a drop and a menu's choice. */
	app.desk.band = 1;
	write_dirs(TEST_USUAL);
	look(&app);
	check("band: holds", shows(&app, "cloud-a.txt"));
	app.desk.band = 0;
	app.drop_active = 1;
	advance(&app, 10U);
	check("drop: holds", shows(&app, "cloud-a.txt"));
	app.drop_active = 0;
	app.request = FM_REQUEST_CONTEXT;
	advance(&app, 10U);
	check("menu: holds", shows(&app, "cloud-a.txt"));
	app.request = FM_REQUEST_NONE;
	advance(&app, 10U);
	settle(&app);
	check("all ended: this computer's folder", shows(&app, "local-0.txt") && app.desk.account[0] == '\0');

	/* The daemon going is held the same way. */
	write_account("acc", "Cloud/OneDrive/Desk");
	look(&app);
	settle(&app);
	app.desk.pressing = 1;
	table_clear();
	advance(&app, 10U);
	check("press: holds a folder that went", !app.desk.waiting);
	app.desk.pressing = 0;
	advance(&app, 10U);
	check("press ended: waits", app.desk.waiting);

	/* A copy under way does not hold: it goes on to its folder. */
	write_dirs(TEST_USUAL);
	look(&app);
	settle(&app);
	make_folder("Copies");
	path_of(path, sizeof(path), "Desktop/local-0.txt");
	path_of(destination, sizeof(destination), "Copies");
	paths[0] = path;
	error = fm_action_transfer(&app, FM_TASK_COPY, paths, 1U, destination);
	check("copy: started", error == 0 && app.task_count == 1);
	table_add("acc", "Cloud/OneDrive");
	write_account("acc", "Cloud/OneDrive/Desk");
	test_now += 2100U;
	app.now = test_now;
	fm_desktop_folder_tick(&app, 1);
	check("copy: does not hold", strcmp(app.desk.account, "acc") == 0);
	settle(&app);
	advance(&app, 500U);
	settle(&app);
	check("copy: done into its folder", entries_of("Copies") == 3 && app.task_count == 0);

	stop(&app);
}

/* While the folder is waited for, nothing is made, moved, opened or asked of it. */
static void
check_refused(void)
{
	static struct fm_app app;
	int local;
	int cloud;
	int home;

	write_dirs(TEST_USUAL);
	table_clear();
	start(&app, 1, 1);

	/* Something on the clipboard to paste. */
	fm_select_only(fm_ui_tab(&app), 0);
	action(&app, FM_ACTION_COPY);
	write_account("acc", "Cloud/OneDrive/Desk");
	look(&app);
	check("refused: waiting", app.desk.waiting);
	local = entries_of("Desktop");
	cloud = entries_of("Cloud/OneDrive/Desk");
	home = entries_of(".");

	/* Paste and a new folder say why. */
	app.message[0] = '\0';
	key(&app, TEST_KEY_V, FM_MOD_CTRL);
	check("refused: Ctrl+V says why", strstr(app.message, "ready") != NULL);
	app.message[0] = '\0';
	key(&app, TEST_KEY_N, FM_MOD_CTRL | FM_MOD_SHIFT);
	check("refused: Ctrl+Shift+N says why", strstr(app.message, "ready") != NULL);
	app.message[0] = '\0';
	action(&app, FM_ACTION_NEW_FOLDER);
	check("refused: New Folder says why", strstr(app.message, "ready") != NULL);
	app.message[0] = '\0';
	action(&app, FM_ACTION_PASTE);
	check("refused: Paste says why", strstr(app.message, "ready") != NULL);

	/* A message speaks instead of the words. */
	fm_ui_message(&app, "hello note");
	advance(&app, 1500U);
	draw(&app);
	check("refused: the message instead of the words", drawn("hello note") && !drawn("Getting the") && app.desk.chip.width == 0);
	check("refused: no turn with a message", fm_desktop_folder_due(&app) > test_now);

	/* Clicks, the menu, the keys of the items and a drop. */
	app.request = FM_REQUEST_NONE;
	button(&app, FM_BUTTON_RIGHT, 1, 40, 40);
	button(&app, FM_BUTTON_LEFT, 1, TEST_WIDTH - 60, 60);
	button(&app, FM_BUTTON_LEFT, 0, TEST_WIDTH - 60, 60);
	key(&app, TEST_KEY_DELETE, 0U);
	key(&app, TEST_KEY_A, FM_MOD_CTRL);
	check("refused: no menu, no band, no dialog", app.request == FM_REQUEST_NONE && !app.desk.band && app.dialog == FM_DIALOG_NONE);
	app.drop_files = 1;
	app.drop_active = 1;
	drop(&app, FM_EVENT_DROP_ENTER, TEST_WIDTH - 60, 60);
	drop(&app, FM_EVENT_DROP_MOTION, TEST_WIDTH - 60, 60);
	check("refused: a drag has no target", app.drag_target == FM_DRAG_NONE && app.desk.drop_item == -1);
	drop(&app, FM_EVENT_DROP, TEST_WIDTH - 60, 60);
	check("refused: a drop asks nothing", app.request != FM_REQUEST_DROP && app.request != FM_REQUEST_DROP_ASK && app.request != FM_REQUEST_DRAG_OUT);
	app.drop_files = 0;
	app.drop_active = 0;
	app.request = FM_REQUEST_NONE;
	advance(&app, 500U);
	check("refused: nothing made or moved", entries_of("Desktop") == local && entries_of("Cloud/OneDrive/Desk") == cloud && entries_of(".") == home && app.task_count == 0);

	/* The wallpaper's choice passes (it is no folder's). */
	check("refused: still waiting", app.desk.waiting);

	stop(&app);
}

/* A normal window lists the Desktop's new folder in its sidebar and stays where it is. */
static void
check_window(void)
{
	static struct fm_app app;
	char cloud[FM_PATH_MAX];
	char usual[FM_PATH_MAX];
	const char *desktop_place;
	const char *shown;
	int index;

	write_dirs(TEST_USUAL);
	table_clear();
	path_of(cloud, sizeof(cloud), "Cloud/OneDrive/Desk");
	path_of(usual, sizeof(usual), "Desktop");
	start(&app, 0, 1);
	look(&app);
	write_account("acc", "Cloud/OneDrive/Desk");
	look(&app);
	desktop_place = "";
	for (index = 0; index < app.places.count; index++) {
		if (app.places.items[index].desktop)
			desktop_place = app.places.items[index].location.path;
	}
	check("window: the sidebar's Desktop follows", strcmp(desktop_place, cloud) == 0);
	shown = fm_ui_tab(&app)->history[fm_ui_tab(&app)->history_index].location.path;
	check("window: stays where it is", strcmp(shown, usual) == 0 && !app.desk.waiting);
	stop(&app);
}

/* A desktop opened on a folder named on the command line follows nothing. */
static void
check_explicit(void)
{
	static struct fm_app app;
	char folder[FM_PATH_MAX];
	int error;

	write_dirs(TEST_USUAL);
	table_clear();
	path_of(folder, sizeof(folder), "Other");
	memset(&app, 0, sizeof(app));
	app.now = test_now;
	error = fm_app_init(&app, &test_text, folder);
	if (error != 0)
		exit(2);
	app.desktop = 1;
	app.dirs_seen = -1;
	fm_desktop_folder_begin(&app);
	settle(&app);
	write_account("acc", "Cloud/OneDrive/Desk");
	look(&app);
	look(&app);
	settle(&app);
	draw(&app);
	check("explicit folder: stays", shows(&app, "other.txt") && !app.desk.waiting);
	stop(&app);
}
