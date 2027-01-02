/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window never waits for a slow folder: the calls on one folder of the
 * test's home are held back behind a gate, and the window's operations are
 * driven while they are held.  The window's thread must not make such a
 * call itself.  The reads of a file being copied from that folder can be
 * held too, to stop, fail or close the window half way through a copy,
 * where the source and what was being replaced must stay.
 *
 *   test FONT FALLBACK WORKDIR
 */

#include "files.h"
#include "mounts.h"
#include "userland/desktop/preview/client.h"

#include "work.h"

#include <keiland/keiland.h>

#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Marks parameters intentionally unused in the host stubs. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The window's size, and how many words one frame may draw and how long each is kept. */
#define TEST_WIDTH		1120
#define TEST_HEIGHT		720
#define TEST_DRAWN		256
#define TEST_TEXT		128

/*
 * The gate before the slow folder: whether the calls are held, how many
 * threads wait at it, how many calls on the folder itself were opened, and
 * how many calls the window's own thread made under it.  Holding only the
 * items lets the folder be listed and lets a given number of its items be
 * asked (-1 when the items are not held this way).  The lock protects all
 * of them; slow is set once before the calls are held.
 */
static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_change = PTHREAD_COND_INITIALIZER;
static int gate_closed;
static int gate_window_waits;
static int gate_window_passes;
static unsigned gate_blocked;
static unsigned gate_opens;
static unsigned gate_window_calls;
static int gate_items_left = -1;
static char gate_slow[FM_PATH_MAX];
static pthread_t gate_window_thread;

/*
 * The reads of the last file of the slow folder a thread other than the
 * window's opened: how many are let through before one is held (-1: none is
 * held), whether the held one then fails, and whether one is held now.  The
 * gate's lock protects them.
 */
static int gate_read_fd = -1;
static int gate_reads_let = -1;
static int gate_read_fail;
static int gate_read_held;

/* The bytes of the large file copied, several of a copy's chunks, and of the small file it replaces. */
#define TEST_BIG		(1024 * 1024)
#define TEST_OLD		7

/* The thumbnails' children started: how many, and whether each was given a time to take. */
static unsigned test_made;
static unsigned test_made_untimed;

/* The words the last frame drew. */
static char test_drawn[TEST_DRAWN][TEST_TEXT];
static unsigned test_drawn_count;

/* The last file the desktop was told was opened. */
static char test_opened[FM_PATH_MAX];

/* The recent file the Today page lists, when set. */
static char test_recent[FM_PATH_MAX];

/* The time the app is told at each tick, in milliseconds, and the folder that answers at once. */
static uint64_t test_now = 1000000U;
static char test_fast[FM_PATH_MAX];

/* Whether stat on the slow folder fails, as when its server stops answering, and the errno value opening it fails with. */
static int test_stat_fails;
static int test_open_error;

/* A link that leads to what stands for another file system (empty for none). */
static char test_far[FM_PATH_MAX];

/* The checks made and failed. */
static unsigned test_checks;
static unsigned test_failures;

int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
DIR *__real_opendir(const char *path);
DIR *__wrap_opendir(const char *path);
int __real_stat(const char *path, struct stat *status);
int __wrap_stat(const char *path, struct stat *status);
int __real_lstat(const char *path, struct stat *status);
int __wrap_lstat(const char *path, struct stat *status);
int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...);
ssize_t __real_read(int descriptor, void *buffer, size_t size);
ssize_t __wrap_read(int descriptor, void *buffer, size_t size);

static void check(const char *name, int condition);
static void gate_pass(const char *path, int call);
static void gate_hold_items(int left);
static void gate_wait_held(void);
static unsigned count_known(struct fm_app *app);
static void test_names_first(struct fm_app *app);
static void test_leave_named(struct fm_app *app);
static void test_open_folder_unknown(struct fm_app *app);
static void test_unanswered(struct fm_app *app);
static void gate_close(void);
static void gate_open(void);
static void *gate_open_later(void *argument);
static void setup_home(const char *home);
static void make_folder(const char *path);
static void make_file(const char *path);
static void make_lines(const char *path, int bytes);
static void gate_reset_calls(void);
static unsigned gate_count_opens(void);
static void gate_wait_blocked(void);
static void go_folder(struct fm_app *app, const char *path);
static void tick(struct fm_app *app, uint64_t step);
static void settle(struct fm_app *app);
static int find_item(struct fm_app *app, const char *name);
static int name_selected(struct fm_app *app, const char *name);
static void test_go_returns(struct fm_app *app);
static void test_read_folder(struct fm_app *app);
static void test_back_drops(struct fm_app *app);
static void test_tabs(struct fm_app *app);
static void test_reload(struct fm_app *app);
static void test_select_paths(struct fm_app *app);
static void test_checks_folder(struct fm_app *app);
static void test_waiting(struct fm_app *app);
static void move_folder_time(const char *path, time_t at);
static int drawn_has(const char *word);
static int drawn_contains(const char *part);
static void draw_window(struct fm_app *app);
static void test_words(struct fm_app *app);
static void test_new_folder(struct fm_app *app);
static void test_recent_file(struct fm_app *app);
static void test_served_places(struct kl_text *text, const char *work_dir);
static struct fm_place *find_place(struct fm_app *app, const char *path);
static void served_setup(const char *work_dir);
static void served_start(struct fm_app *app, struct kl_text *text);
static void served_visit(struct fm_app *app, unsigned kind);
static void test_cut_marks(struct fm_app *app);
static void test_desktop_places(struct fm_app *app);
static void test_counts(struct fm_app *app);
static void settle_counts(struct fm_app *app);
static void test_thumbs(struct fm_app *app);
static void settle_thumbs(struct fm_app *app);
static int shows_thumb(struct fm_app *app, const char *name);
static void mount_slow(void);
static void test_typed_moves(struct fm_app *app);
static void test_suggestions(struct fm_app *app);
static void type_path(struct fm_app *app, const char *path);
static void titlebar_path(struct fm_app *app, unsigned kind, uint32_t detail, const char *text);
static void settle_suggestions(struct fm_app *app);
static void test_drops(struct fm_app *app);
static void test_replace_server(void);
static void drop_one(struct fm_app *app, unsigned operation, const char *source, const char *folder);
static void test_start_paths(struct kl_text *text);
static void gate_pass_window(int pass);
static void test_drop_silent(struct fm_app *app);
static void test_drop_stops(struct fm_app *app);
static void test_release_copying(struct kl_text *text);
static void test_drop_names(struct fm_app *app);
static void test_names_merge(struct fm_app *app);
static void test_cut_names(struct fm_app *app);
static void test_cut_twice(struct fm_app *app);
static void clipboard_put(unsigned mode, const char *source);
static int clipboard_holds(unsigned mode, const char *source);
static void test_release_looking(struct kl_text *text);
static void test_release_asking(struct kl_text *text);
static void test_drop_changes(struct fm_app *app);
static void change_drop(struct fm_app *app, const char *source, const char *here);
static void test_drop_again(struct fm_app *app);
static void test_taken_late(struct fm_app *app);
static void *gate_open_soon(void *argument);
static int wait_question(struct fm_app *app);
static int asked_about(const struct fm_app *app, const char *name);
static uint64_t milliseconds(void);
static void test_noted_once(void);
static void read_hold(int let);
static void read_wait_held(void);
static void read_let_go(int fail);
static void *read_let_go_later(void *argument);
static void drop_start(struct fm_app *app, const char *source, const char *folder);
static void drop_finish(struct fm_app *app);
static long file_size(const char *path);
static void start_app(struct fm_app *app, struct kl_text *text, const char *start);

/* Runs the checks: the fonts, a home of the test's own, then each scene. */
int
main(
	int argc,
	char **argv)
{
	static struct fm_app app;
	static struct kl_text text;
	char home[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	int error;
	int index;

	/* Each failure is seen even when the sanitizers end the run. */
	(void)setvbuf(stdout, NULL, _IOLBF, 0U);

	/* The fonts and a work folder. */
	if (argc < 4) {
		fprintf(stderr, "usage: %s FONT FALLBACK WORKDIR\n", argv[0]);
		return 2;
	}
	gate_window_thread = pthread_self();

	/* The home, a folder that answers at once, and the folder whose calls are held. */
	snprintf(home, sizeof(home), "%s/home", argv[3]);
	setup_home(home);
	snprintf(gate_slow, sizeof(gate_slow), "%s/slow", argv[3]);
	make_folder(gate_slow);
	for (index = 0; index < 12; index++) {
		snprintf(path, sizeof(path), "%s/item-%02d.txt", gate_slow, index);
		make_lines(path, 12 - index);
	}

	snprintf(test_fast, sizeof(test_fast), "%s/fast", argv[3]);
	make_folder(test_fast);
	snprintf(path, sizeof(path), "%s/a.txt", test_fast);
	make_file(path);
	snprintf(path, sizeof(path), "%s/b.txt", test_fast);
	make_file(path);

	/* The fonts and the palette the drawing uses. */
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "files-async: fonts\n");
		return 2;
	}
	fm_palette_set();

	/* Until the mounts are told, only the file system can tell whether a drop stays on one. */
	check("untold: the mounts do not tell the file systems apart", fm_mounts_same(home, gate_slow) == -1);

	/* The sidebar, Today and Recents over a slow mount, before and after the mounts are told. */
	test_served_places(&text, argv[3]);

	/* The other scenes run with the mounts told: none of them a server's. */
	setup_home(home);
	fm_mounts_set(NULL, 0U);

	/* The app at the home. */
	error = fm_app_init(&app, &text, home);
	if (error != 0)
		return 2;

	/* The scenes. */
	test_go_returns(&app);
	test_read_folder(&app);
	test_back_drops(&app);
	test_tabs(&app);
	test_reload(&app);
	test_select_paths(&app);
	test_checks_folder(&app);
	test_waiting(&app);
	test_words(&app);
	test_new_folder(&app);
	test_recent_file(&app);
	test_cut_marks(&app);
	test_desktop_places(&app);
	test_names_first(&app);
	test_leave_named(&app);
	test_open_folder_unknown(&app);
	test_unanswered(&app);
	test_counts(&app);
	test_thumbs(&app);
	test_typed_moves(&app);
	test_suggestions(&app);
	test_drops(&app);
	test_replace_server();
	test_drop_silent(&app);
	test_drop_stops(&app);
	test_drop_names(&app);
	test_names_merge(&app);
	test_cut_names(&app);
	test_cut_twice(&app);
	test_drop_changes(&app);
	test_drop_again(&app);
	test_taken_late(&app);
	test_noted_once();

	/* The window closes while a folder is being read; then the folder answers. */
	go_folder(&app, test_fast);
	gate_close();
	go_folder(&app, gate_slow);
	gate_wait_blocked();
	fm_desktop_release(&app.desk);
	fm_app_release(&app);
	gate_open();

	/* The first place a window is started on. */
	test_start_paths(&text);

	/* The window closes while an operation is at work. */
	test_release_copying(&text);

	/* The window closes while the names are being looked at. */
	test_release_looking(&text);

	/* The window closes while it asks about a name, and while an answer is carried out. */
	test_release_asking(&text);

	/* The threads of any reading finish, and the fonts go. */
	usleep(300000U);
	kl_text_close(&text);

	/* The outcome. */
	printf("files-async: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("files-async: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("files-async: PASS\n");
	return 0;
}

/* Makes a text file of this many bytes, one short line. */
static void
make_lines(
	const char *path,
	int bytes)
{
	FILE *file;
	int index;

	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	for (index = 0; index + 1 < bytes; index++)
		fputc('a', file);
	fputc('\n', file);
	fclose(file);
}

/* Tells whether a word of the last frame holds a part. */
static int
drawn_contains(
	const char *part)
{
	unsigned index;

	for (index = 0U; index < test_drawn_count; index++) {
		if (strstr(test_drawn[index], part) != NULL)
			return 1;
	}
	return 0;
}

/* Counts the items of the folder shown whose figures are there. */
static unsigned
count_known(
	struct fm_app *app)
{
	struct fm_tab *tab;
	unsigned known;
	size_t index;

	tab = fm_ui_tab(app);
	known = 0U;
	for (index = 0U; index < tab->listing.count; index++) {
		if (tab->listing.entries[index].known != 0)
			known++;
	}
	return known;
}

/* The names show before the items are asked, the figures come a part at a time, and one sort follows the end. */
static void
test_names_first(
	struct fm_app *app)
{
	struct fm_tab *tab;
	char opened[FM_PATH_MAX];
	char bytes[32];
	const struct fm_entry *entry;
	uint64_t total;
	size_t index;
	size_t unknown;
	int right;
	int number;
	unsigned sort;

	gate_open();
	go_folder(app, test_fast);
	settle(app);
	sort = app->sort;
	app->sort = FM_SORT_SIZE;
	app->sort_reverse = 0;

	/* No item is asked yet. */
	gate_reset_calls();
	gate_hold_items(0);
	go_folder(app, gate_slow);
	gate_wait_held();
	tick(app, 1U);
	tab = fm_ui_tab(app);
	check("names: shown before the items are asked", tab->reading != NULL && !tab->listed && tab->named && tab->listing.count == 12U);
	check("names: no figures yet", count_known(app) == 0U);
	check("names: in the names' order", tab->listing.count == 12U && strcmp(tab->listing.entries[0].name, "item-00.txt") == 0 && strcmp(tab->listing.entries[11].name, "item-11.txt") == 0);
	check("names: the window's thread makes no call on the folder", gate_window_calls == 0U);
	tick(app, 400U);
	check("names: nothing is waited for once shown", fm_ui_waited(app) == 0U && app->waited_stage == 0);
	app->show_preview = 1;
	draw_window(app);
	check("names: the title says more is coming", drawn_has("12 items, loading\xe2\x80\xa6"));
	check("names: no size or date of an item not asked", !drawn_has("Zero bytes") && !drawn_has("Loading\xe2\x80\xa6"));
	app->view = FM_VIEW_LIST;
	draw_window(app);
	check("names: the list leaves the figures blank", drawn_has("item-00.txt") && !drawn_has("Zero bytes") && !drawn_contains("1970"));
	app->view = FM_VIEW_ICONS;

	/* An item without figures is selected: its content is not read, and no part of a total is given. */
	fm_select_only(tab, find_item(app, "item-03.txt"));
	draw_window(app);
	check("names: the preview does not read an item not asked", app->peek.text == NULL);
	total = 1U;
	(void)fm_select_count(tab, &total);
	check("names: no total while a file has no size", total == 0U);

	/* Five items answer. */
	gate_hold_items(5);
	gate_wait_held();
	app->dirty = 0;
	tick(app, 1U);
	tab = fm_ui_tab(app);
	check("part: the figures that came are put in", count_known(app) == 5U && app->dirty);
	right = 0;
	for (index = 0U; index < tab->listing.count; index++) {
		entry = &tab->listing.entries[index];
		number = atoi(entry->name + strlen("item-"));
		if (entry->known != 0 && entry->size == (uint64_t)(12 - number))
			right++;
	}
	check("part: each figure at its own item", right == 5);
	check("part: the order stays", strcmp(tab->listing.entries[0].name, "item-00.txt") == 0);

	/* A file without figures is opened: it is selected, and opens at the end. */
	unknown = 0U;
	while (unknown + 1U < tab->listing.count && tab->listing.entries[unknown].known != 0)
		unknown++;
	snprintf(opened, sizeof(opened), "%s", tab->listing.entries[unknown].path);
	test_opened[0] = '\0';
	fm_ui_open(app, (int)unknown);
	check("open: waits for the figures", tab->open_listed && test_opened[0] == '\0' && tab->cursor == (int)unknown && tab->listing.entries[unknown].selected);
	tab->scroll = 7;

	/* All of them answer. */
	gate_open();
	settle(app);
	tab = fm_ui_tab(app);
	check("end: listed with every figure", tab->listed && !tab->named && count_known(app) == 12U);
	check("end: sorted as chosen", tab->listing.count == 12U && strcmp(tab->listing.entries[0].name, "item-11.txt") == 0 && strcmp(tab->listing.entries[11].name, "item-00.txt") == 0);
	check("end: the cursor and the scroll stay", tab->cursor >= 0 && strcmp(tab->listing.entries[tab->cursor].path, opened) == 0 && tab->scroll == 7);
	check("open: opened once listed", strcmp(test_opened, opened) == 0);
	app->quicklook = -1;
	fm_look_close(app);
	draw_window(app);
	snprintf(bytes, sizeof(bytes), "12 items");
	check("end: the title says no more", drawn_has(bytes) && !drawn_has("12 items, loading\xe2\x80\xa6"));
	check("end: the preview reads the item now", app->peek.text != NULL);
	app->show_preview = 0;
	app->sort = sort;
}

/* A folder left while only its names are shown keeps the scroll and cursor seen. */
static void
test_leave_named(
	struct fm_app *app)
{
	struct fm_tab *tab;

	gate_open();
	go_folder(app, test_fast);
	settle(app);
	gate_hold_items(0);
	go_folder(app, gate_slow);
	gate_wait_held();
	tick(app, 1U);
	tab = fm_ui_tab(app);
	check("leave: named", tab->named && tab->listing.count == 12U);
	fm_select_only(tab, find_item(app, "item-04.txt"));
	tab->scroll = 5;
	go_folder(app, test_fast);
	fm_ui_back(app);
	tick(app, 1U);
	tab = fm_ui_tab(app);
	if (!tab->named)
		(void)fm_work_wait(tab->reading, 500U);
	tick(app, 1U);
	check("leave: back shows the names with the place left", tab->named && tab->scroll == 5 && tab->cursor >= 0 && strcmp(tab->listing.entries[tab->cursor].name, "item-04.txt") == 0);
	/* A file opened and then given up (Esc) stays unopened. */
	test_opened[0] = '\0';
	fm_ui_open(app, find_item(app, "item-02.txt"));
	check("leave: waits to open", tab->open_listed && tab->cursor >= 0);
	fm_select_none(tab);
	gate_open();
	settle(app);
	tab = fm_ui_tab(app);
	check("leave: a selection given up stays given up", tab->listed && !name_selected(app, "item-04.txt") && !name_selected(app, "item-02.txt"));
	check("leave: an opening given up does not happen", test_opened[0] == '\0');
}

/* A folder without figures opens at once: its kind came with its name. */
static void
test_open_folder_unknown(
	struct fm_app *app)
{
	struct fm_tab *tab;
	char path[FM_PATH_MAX];
	char moved[FM_PATH_MAX];
	int index;

	snprintf(path, sizeof(path), "%s/sub", gate_slow);
	make_folder(path);
	gate_open();
	go_folder(app, test_fast);
	settle(app);
	gate_hold_items(0);
	go_folder(app, gate_slow);
	gate_wait_held();
	tick(app, 1U);
	index = find_item(app, "sub");
	check("folder: listed by name", index >= 0);
	if (index >= 0)
		fm_ui_open(app, index);
	tab = fm_ui_tab(app);
	check("folder: opens at once", strcmp(tab->history[tab->history_index].location.path, path) == 0);
	gate_open();
	settle(app);

	/* The folder leaves the slow one again, so that the counts of the items hold. */
	snprintf(moved, sizeof(moved), "%s-moved", path);
	if (rename(path, moved) != 0)
		exit(2);
}

/* A server that does not answer says so; other failures, and the computer's own disk, say the folder can't be opened. */
static void
test_unanswered(
	struct fm_app *app)
{
	struct kl_machine_mount mount;

	check("errno: a server that does not answer", fm_dir_unanswered(EIO) && fm_dir_unanswered(ETIMEDOUT) && fm_dir_unanswered(ENOTCONN) && fm_dir_unanswered(ESTALE) && fm_dir_unanswered(EHOSTUNREACH) && fm_dir_unanswered(ECONNRESET));
	check("errno: other failures", !fm_dir_unanswered(0) && !fm_dir_unanswered(EACCES) && !fm_dir_unanswered(ENOENT) && !fm_dir_unanswered(ENOMEM));

	gate_open();
	go_folder(app, test_fast);
	settle(app);
	test_open_error = EIO;
	go_folder(app, gate_slow);
	settle(app);
	draw_window(app);
	check("errno: the computer's own disk", drawn_has("This folder can't be opened.") && !drawn_has("The server doesn't answer."));
	memset(&mount, 0, sizeof(mount));
	snprintf(mount.path, sizeof(mount.path), "%s", gate_slow);
	snprintf(mount.type, sizeof(mount.type), "userfs");
	fm_mounts_set(&mount, 1U);
	draw_window(app);
	check("errno: a mount whose server does not answer", drawn_has("The server doesn't answer."));
	test_open_error = EACCES;
	go_folder(app, test_fast);
	go_folder(app, gate_slow);
	settle(app);
	draw_window(app);
	check("errno: a mount's other failure", drawn_has("This folder can't be opened."));
	test_open_error = 0;
	fm_mounts_set(NULL, 0U);
	go_folder(app, test_fast);
	settle(app);
}

/* Lets a call on the slow folder wait while the gate holds it, and counts the window's own (call: 0 stat, 1 opendir, 2 lstat). */
static void
gate_pass(
	const char *path,
	int call)
{
	struct timespec until;
	size_t length;
	int match;
	int window;
	int error;

	/* Only the folder held, and what is under it. */
	length = strlen(gate_slow);
	if (length == 0U || path == NULL)
		return;
	match = strncmp(path, gate_slow, length);
	if (match != 0 || (path[length] != '\0' && path[length] != '/'))
		return;

	pthread_mutex_lock(&gate_lock);

	/* The calls made, and the window's own. */
	window = pthread_equal(pthread_self(), gate_window_thread);
	if (window)
		gate_window_calls++;
	if (call == 1 && path[length] == '\0')
		gate_opens++;

	/* A change the window itself makes to the folder goes on at once. */
	if (window && gate_window_passes) {
		pthread_mutex_unlock(&gate_lock);
		return;
	}

	/* Holding only the items: the folder answers, and as many items as are left are asked. */
	if (gate_items_left >= 0 && (call != 2 || path[length] != '/')) {
		pthread_mutex_unlock(&gate_lock);
		return;
	}
	/* Waits until the gate opens; the window itself gives up after a while, so that a wrong wait fails and does not hang. */
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += 3;
	while (gate_closed || gate_items_left == 0) {
		gate_blocked++;
		pthread_cond_broadcast(&gate_change);
		if (window) {
			gate_window_waits = 1;
			error = pthread_cond_timedwait(&gate_change, &gate_lock, &until);
		} else {
			error = pthread_cond_wait(&gate_change, &gate_lock);
		}
		gate_blocked--;
		if (window && error == ETIMEDOUT)
			break;
	}

	/* An item let through takes one of those left. */
	if (gate_items_left > 0)
		gate_items_left--;

	pthread_mutex_unlock(&gate_lock);
}

/* Holds the calls on the slow folder back from here on. */
static void
gate_close(void)
{
	pthread_mutex_lock(&gate_lock);
	gate_closed = 1;
	pthread_mutex_unlock(&gate_lock);
}

/* Lets the held calls go on. */
static void
gate_open(void)
{
	pthread_mutex_lock(&gate_lock);
	gate_closed = 0;
	gate_items_left = -1;
	pthread_cond_broadcast(&gate_change);
	pthread_mutex_unlock(&gate_lock);
}

/* Lets the folder answer and this many more of its items be asked, holding the rest. */
static void
gate_hold_items(
	int left)
{
	pthread_mutex_lock(&gate_lock);
	gate_closed = 0;
	gate_items_left = left;
	pthread_cond_broadcast(&gate_change);
	pthread_mutex_unlock(&gate_lock);
}

/* Waits until a reading stands at an item held, with no more items let through. */
static void
gate_wait_held(void)
{
	struct timespec until;
	int error;

	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += 5;
	pthread_mutex_lock(&gate_lock);
	error = 0;
	while ((gate_items_left != 0 || gate_blocked == 0U) && error == 0)
		error = pthread_cond_timedwait(&gate_change, &gate_lock, &until);
	pthread_mutex_unlock(&gate_lock);
	check("a reading stands at a held item", error == 0);
}

/* Opens the gate after two seconds, for a window that waits at it. */
static void *
gate_open_later(
	void *argument)
{
	UNUSED_PARAMETER(argument);

	/* Long enough that an operation which waited is seen to have. */
	usleep(2000000U);
	gate_open();
	return NULL;
}

/* Counts and names a check that does not hold. */
static void
check(
	const char *name,
	int condition)
{
	/* One more check. */
	test_checks++;
	if (condition)
		return;

	/* One that does not hold is named. */
	test_failures++;
	printf("FAIL %s\n", name);
}

/* Makes the home with its usual folders, and points the environment at it. */
static void
setup_home(
	const char *home)
{
	static const char *const folders[] = {
		"Desktop", "Documents", "Downloads", ".config", ".config/keiland",
		".local", ".local/share", ".cache"
	};
	char path[FM_PATH_MAX];
	unsigned index;

	/* The home and its folders. */
	make_folder(home);
	for (index = 0U; index < sizeof(folders) / sizeof(folders[0]); index++) {
		snprintf(path, sizeof(path), "%s/%s", home, folders[index]);
		make_folder(path);
	}

	/* The environment names them. */
	setenv("HOME", home, 1);
	snprintf(path, sizeof(path), "%s/.config", home);
	setenv("XDG_CONFIG_HOME", path, 1);
	snprintf(path, sizeof(path), "%s/.local/share", home);
	setenv("XDG_DATA_HOME", path, 1);
	snprintf(path, sizeof(path), "%s/.cache", home);
	setenv("XDG_CACHE_HOME", path, 1);
	setenv("XDG_RUNTIME_DIR", home, 1);
}

/* Makes a folder, which may be there already. */
static void
make_folder(
	const char *path)
{
	/* A folder already there is fine. */
	(void)mkdir(path, 0755);
}

/* Makes a small file. */
static void
make_file(
	const char *path)
{
	FILE *file;

	/* A few bytes, or the test cannot go on. */
	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	fputs("item", file);
	fclose(file);
}

/* Going to a slow folder returns while the folder still has not answered. */
static void
test_go_returns(
	struct fm_app *app)
{
	struct fm_location location;
	pthread_t opener;
	int waits;
	int closed;

	/* The gate is closed, and opens by itself after a while. */
	gate_close();
	pthread_create(&opener, NULL, gate_open_later, NULL);

	/* The window goes there. */
	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_FOLDER;
	snprintf(location.path, sizeof(location.path), "%s", gate_slow);
	fm_ui_go(app, &location);

	/* It came back before the gate opened, and asked nothing of the folder itself. */
	pthread_mutex_lock(&gate_lock);
	waits = gate_window_waits;
	closed = gate_closed;
	pthread_mutex_unlock(&gate_lock);
	check("go: returns while the folder is silent", !waits && closed);
	check("go: the window's thread makes no call on the folder", gate_window_calls == 0U);
	pthread_join(opener, NULL);
}

/* Gives a folder a modification time of its own. */
static void
move_folder_time(
	const char *path,
	time_t at)
{
	struct timespec times[2];

	times[0].tv_sec = at;
	times[0].tv_nsec = 0;
	times[1] = times[0];
	(void)utimensat(AT_FDCWD, path, times, 0);
}

/* The check of a shown folder runs away from the window: one at a time, and a silent folder changes nothing. */
static void
test_checks_folder(
	struct fm_app *app)
{
	struct fm_tab *tab;
	struct fm_work *started;
	char path[FM_PATH_MAX];

	gate_open();
	go_folder(app, gate_slow);
	settle(app);
	tab = fm_ui_tab(app);

	/* A check of a silent folder: the window does not wait, and no second one begins. */
	gate_close();
	gate_reset_calls();
	tick(app, 2001U);
	started = tab->check;
	check("check: begun", started != NULL);
	tick(app, 2001U);
	check("check: only one at a time", tab->check == started);
	check("check: the window made no call on the folder", gate_window_calls == 0U);
	check("check: the list stays", tab->listing.count == 12U);
	gate_open();
	settle(app);
	check("check: taken once it answers", tab->check == NULL && tab->listing.count == 12U);

	/* A folder that moved is read again. */
	snprintf(path, sizeof(path), "%s/item-12.txt", gate_slow);
	make_file(path);
	move_folder_time(gate_slow, 1000000000);
	tick(app, 2001U);
	settle(app);
	check("check: a changed folder is read again", tab->listing.count == 13U);

	/* One that stops answering keeps what is shown. */
	test_stat_fails = 1;
	move_folder_time(gate_slow, 1000000001);
	tick(app, 2001U);
	settle(app);
	check("check: a folder that does not answer changes nothing", tab->listing.count == 13U && tab->listing.error == 0);
	test_stat_fails = 0;
	(void)unlink(path);
	tick(app, 2001U);
	settle(app);

	/* A tab left lets its check go. */
	gate_close();
	tick(app, 2001U);
	check("check: begun before the tab is left", tab->check != NULL);
	fm_tabs_duplicate(app);
	check("check: let go when the tab is left", tab->check == NULL);
	gate_open();
	settle(app);
	fm_tabs_close(app, app->tab_index);
}

/* A folder that stays silent: the loop wakes for the words at 300 ms and 10 s, and finds a finished reading at once. */
static void
test_waiting(
	struct fm_app *app)
{
	struct fm_tab *tab;
	int due;

	gate_open();
	go_folder(app, test_fast);
	settle(app);
	gate_close();
	go_folder(app, gate_slow);
	tick(app, 1U);
	tab = fm_ui_tab(app);
	due = fm_ui_due(app, test_now);
	check("waiting: due at 300 ms", due > 0 && due <= 300);
	check("waiting: nothing to say yet", fm_ui_waited(app) < 300U && app->waited_stage == 0);
	app->dirty = 0;
	tick(app, 300U);
	check("waiting: loading words are due", app->waited_stage == 1 && app->dirty);
	app->dirty = 0;
	tick(app, 9800U);
	check("waiting: still waiting words are due", app->waited_stage == 2 && app->dirty);
	check("waiting: the loop sleeps on", fm_ui_wait(app) != 0);

	gate_open();
	(void)fm_work_wait(tab->reading, 5000U);
	check("waiting: a finished reading is not slept over", fm_ui_wait(app) == 0);
	settle(app);
	check("waiting: nothing is waited for after", fm_ui_waited(app) == 0U && app->waited_stage == 0);
}

/* Tells whether the last frame drew a word. */
static int
drawn_has(
	const char *word)
{
	unsigned index;

	for (index = 0U; index < test_drawn_count; index++) {
		if (strcmp(test_drawn[index], word) == 0)
			return 1;
	}
	return 0;
}

/* Draws the window's frame and keeps its words. */
static void
draw_window(
	struct fm_app *app)
{
	static struct kl_canvas canvas;
	static uint32_t pixels[TEST_WIDTH * TEST_HEIGHT];
	static int made;

	if (!made) {
		kl_canvas_init(&canvas, pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
		made = 1;
	}
	app->width = TEST_WIDTH;
	app->height = TEST_HEIGHT;
	test_drawn_count = 0U;
	if (app->desktop) {
		fm_desktop_draw(app, &canvas);
	} else {
		fm_ui_draw(app, &canvas);
	}
}

/* The words of a folder that does not answer: nothing at first, then that it loads, then that it still waits. */
static void
test_words(
	struct fm_app *app)
{
	gate_open();
	go_folder(app, test_fast);
	settle(app);
	app->show_preview = 1;
	draw_window(app);
	check("words: the preview counts the items of a listed folder", drawn_has("2 items"));

	gate_close();
	go_folder(app, gate_slow);
	tick(app, 1U);
	draw_window(app);
	check("words: nothing is said at first", !drawn_has("Nothing here") && !drawn_has("Loading\xe2\x80\xa6"));
	check("words: no count for a folder not listed", !drawn_has("0 items"));
	tick(app, 300U);
	draw_window(app);
	check("words: loading is said", drawn_has("Loading\xe2\x80\xa6") && !drawn_has("Still waiting for an answer."));
	tick(app, 9800U);
	draw_window(app);
	check("words: still waiting is said", drawn_has("Loading\xe2\x80\xa6") && drawn_has("Still waiting for an answer."));
	gate_open();
	settle(app);
	draw_window(app);
	check("words: the listed folder says nothing of loading", !drawn_has("Loading\xe2\x80\xa6"));
	app->show_preview = 0;
}

/* A new folder's name is changed at once only where the folder is listed already. */
static void
test_new_folder(
	struct fm_app *app)
{
	struct fm_tab *tab;
	char path[FM_PATH_MAX];

	gate_open();
	go_folder(app, test_fast);
	settle(app);
	fm_action_new_folder(app);
	check("new folder: named at once where listed", app->focus == FM_FOCUS_RENAME);
	fm_action_rename_end(app, 0);
	snprintf(path, sizeof(path), "%s/untitled folder", test_fast);
	(void)rmdir(path);

	/* A slow folder: the old items stay, and the name is not asked for. */
	go_folder(app, gate_slow);
	settle(app);
	tab = fm_ui_tab(app);
	gate_close();
	gate_window_passes = 1;
	fm_action_new_folder(app);
	gate_window_passes = 0;
	check("new folder: not named while the folder is read", tab->reading != NULL && app->focus != FM_FOCUS_RENAME);
	gate_open();
	settle(app);
	check("new folder: selected once listed", name_selected(app, "untitled folder"));
	snprintf(path, sizeof(path), "%s/untitled folder", gate_slow);
	(void)rmdir(path);
}

/* Finds the sidebar's place of a path, or NULL. */
static struct fm_place *
find_place(
	struct fm_app *app,
	const char *path)
{
	int index;
	int match;

	for (index = 0; index < app->places.count; index++) {
		match = strcmp(app->places.items[index].location.path, path);
		if (match == 0)
			return &app->places.items[index];
	}
	return NULL;
}

/*
 * A home on a slow mount with a favorite, a recent file and a recent folder
 * there, one favorite that is gone on that mount and one gone here; the
 * configuration and the lists are on the computer's own disk.
 */
static void
served_setup(
	const char *work_dir)
{
	char path[FM_PATH_MAX];
	char served[FM_PATH_MAX];
	FILE *file;

	snprintf(served, sizeof(served), "%s/served", work_dir);
	make_folder(served);
	snprintf(path, sizeof(path), "%s/home", served);
	make_folder(path);
	snprintf(path, sizeof(path), "%s/home/Documents", served);
	make_folder(path);
	snprintf(path, sizeof(path), "%s/home/Downloads", served);
	make_folder(path);
	snprintf(path, sizeof(path), "%s/folder", served);
	make_folder(path);
	snprintf(path, sizeof(path), "%s/recent.txt", served);
	make_file(path);
	snprintf(test_recent, sizeof(test_recent), "%s", path);

	/* The environment: the home on the mount, its lists on this computer. */
	snprintf(path, sizeof(path), "%s/home", served);
	setenv("HOME", path, 1);
	snprintf(path, sizeof(path), "%s/served-config", work_dir);
	make_folder(path);
	setenv("XDG_CONFIG_HOME", path, 1);
	snprintf(path, sizeof(path), "%s/served-config/files", work_dir);
	make_folder(path);
	snprintf(path, sizeof(path), "%s/served-data", work_dir);
	make_folder(path);
	setenv("XDG_DATA_HOME", path, 1);
	snprintf(path, sizeof(path), "%s/served-cache", work_dir);
	make_folder(path);
	setenv("XDG_CACHE_HOME", path, 1);

	/* The favorites of the sidebar. */
	snprintf(path, sizeof(path), "%s/served-config/files/sidebar", work_dir);
	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	fprintf(file, "%s/folder\n%s/gone-there\n%s/gone-here\n", served, served, work_dir);
	fclose(file);

	/* The folders opened lately. */
	snprintf(path, sizeof(path), "%s/folder", served);
	fm_home_folder_opened(path);
}

/* Starts an app on the served home with the calls held, and counts what its thread asks of the mount. */
static void
served_start(
	struct fm_app *app,
	struct kl_text *text)
{
	int error;

	gate_close();
	gate_reset_calls();
	error = fm_app_init(app, text, NULL);
	if (error != 0)
		exit(2);
	tick(app, 1U);
	tick(app, 2001U);
	draw_window(app);
}

/* Goes to Today or Recents. */
static void
served_visit(
	struct fm_app *app,
	unsigned kind)
{
	struct fm_location location;

	memset(&location, 0, sizeof(location));
	location.kind = kind;
	snprintf(location.path, sizeof(location.path), "%s", app->home);
	fm_ui_go(app, &location);
}

/* A slow mount is not asked about to show the sidebar, Today or Recents; before the mounts are told nothing is asked either. */
static void
test_served_places(
	struct kl_text *text,
	const char *work_dir)
{
	static struct fm_app app;
	struct kl_machine_mount mount;
	struct fm_place *place;
	struct fm_tab *tab;
	char slow[FM_PATH_MAX];
	char served[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	int index;

	/* The gate stands before the served folder in this scene; the window's own calls are counted and go on. */
	snprintf(slow, sizeof(slow), "%s", gate_slow);
	snprintf(served, sizeof(served), "%s/served", work_dir);
	served_setup(work_dir);
	pthread_mutex_lock(&gate_lock);
	snprintf(gate_slow, sizeof(gate_slow), "%s", served);
	gate_window_passes = 1;
	pthread_mutex_unlock(&gate_lock);

	/* Before the mounts are told: nothing is asked, and everything is shown. */
	served_start(&app, text);
	check("untold: start and Today ask nothing", gate_window_calls == 0U);
	snprintf(path, sizeof(path), "%s/gone-there", served);
	place = find_place(&app, path);
	check("untold: a favorite there is not pale", place != NULL && !place->missing);
	gate_reset_calls();
	served_visit(&app, FM_LOCATION_RECENTS);
	draw_window(&app);
	check("untold: Recents asks nothing", gate_window_calls == 0U);
	check("untold: Recents lists the file", fm_ui_tab(&app)->listing.count == 1U);
	gate_open();
	fm_app_release(&app);

	/* The mounts told, the home's one served by another machine. */
	memset(&mount, 0, sizeof(mount));
	snprintf(mount.path, sizeof(mount.path), "%s", served);
	snprintf(mount.type, sizeof(mount.type), "userfs");
	fm_mounts_set(&mount, 1U);
	served_start(&app, text);
	check("served: start and Today ask nothing", gate_window_calls == 0U);
	snprintf(path, sizeof(path), "%s/folder", served);
	place = find_place(&app, path);
	check("served: a favorite there is shown", place != NULL && !place->missing);
	snprintf(path, sizeof(path), "%s/gone-there", served);
	place = find_place(&app, path);
	check("served: a favorite gone there is not pale", place != NULL && !place->missing);
	snprintf(path, sizeof(path), "%s/gone-here", work_dir);
	place = find_place(&app, path);
	check("served: a favorite gone here is pale", place != NULL && place->missing);
	check("served: the cards are shown without counts", app.dashboard.card_count > 0);
	for (index = 0; index < app.dashboard.card_count; index++)
		check("served: a card there has no count", app.dashboard.cards[index].count < 0 && app.dashboard.cards[index].modified == 0);
	check("served: the recent file is listed", app.dashboard.recent_count == 1);
	check("served: the recent folder is listed", app.dashboard.folder_count == 1);
	check("served: the cards are not stale", fm_home_stale(&app) == 0 && gate_window_calls == 0U);

	/* Recents: the file is listed with its name, its size and time left blank, and opens at once. */
	gate_reset_calls();
	served_visit(&app, FM_LOCATION_RECENTS);
	app.view = FM_VIEW_LIST;
	draw_window(&app);
	tick(&app, 2001U);
	check("served: Recents asks nothing", gate_window_calls == 0U);
	tab = fm_ui_tab(&app);
	check("served: Recents lists the file without figures",
	    tab->listing.count == 1U && tab->listing.entries[0].known == 0 &&
	    tab->listing.entries[0].detail != NULL && tab->listing.entries[0].extra_time == (time_t)1000000000);
	check("served: no size or date is drawn", drawn_has("recent.txt") && !drawn_has("Zero bytes") && !drawn_contains("1970"));
	test_opened[0] = '\0';
	gate_open();
	fm_ui_open(&app, 0);
	check("served: a recent file opens at once", !tab->open_listed && strcmp(test_opened, test_recent) == 0);
	app.quicklook = -1;
	fm_look_close(&app);
	fm_app_release(&app);

	/* The slow folder of the other scenes again. */
	test_recent[0] = '\0';
	pthread_mutex_lock(&gate_lock);
	snprintf(gate_slow, sizeof(gate_slow), "%s", slow);
	gate_window_calls = 0U;
	gate_window_waits = 0;
	gate_window_passes = 0;
	pthread_mutex_unlock(&gate_lock);
}

/* A recent file of a slow folder is selected and opened once the folder is listed. */
static void
test_recent_file(
	struct fm_app *app)
{
	struct fm_location location;
	struct fm_tab *tab;
	char path[FM_PATH_MAX];

	gate_open();
	snprintf(path, sizeof(path), "%s/item-02.txt", gate_slow);
	snprintf(test_recent, sizeof(test_recent), "%s", path);
	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_TODAY;
	snprintf(location.path, sizeof(location.path), "%s", app->home);
	fm_ui_go(app, &location);
	check("recent: listed on Today", app->dashboard.recent_count == 1);

	gate_close();
	test_opened[0] = '\0';
	fm_home_click(app, FM_HIT_RECENT, 0, 1);
	tab = fm_ui_tab(app);
	check("recent: opens once listed", tab->reading != NULL && tab->open_listed && test_opened[0] == '\0');
	gate_open();
	settle(app);
	check("recent: selected", name_selected(app, "item-02.txt"));
	check("recent: opened", strcmp(test_opened, path) == 0);
	app->quicklook = -1;
	fm_look_close(app);
	test_recent[0] = '\0';
}

/* The cut marks of a listing follow the clipboard when the folder is read again. */
static void
test_cut_marks(
	struct fm_app *app)
{
	struct fm_tab *tab;
	char path[FM_PATH_MAX];
	char *paths[1];
	int index;

	gate_open();
	go_folder(app, gate_slow);
	settle(app);
	tab = fm_ui_tab(app);
	snprintf(path, sizeof(path), "%s/item-01.txt", gate_slow);
	paths[0] = path;
	(void)fm_clip_set(FM_CLIP_CUT, paths, 1U);

	gate_close();
	fm_ui_reload(app, tab);
	index = find_item(app, "item-01.txt");
	check("cut: marked at once on the items shown", index >= 0 && tab->listing.entries[index].cut);
	(void)fm_clip_set(FM_CLIP_COPY, paths, 1U);
	fm_ui_reload(app, tab);
	check("cut: unmarked at once", !tab->listing.entries[index].cut);
	gate_open();
	settle(app);
	index = find_item(app, "item-01.txt");
	check("cut: unmarked after the reading", index >= 0 && !tab->listing.entries[index].cut);
	fm_clip_clear();
}

/* The desktop keeps the places saved for icons until its folder is listed. */
static void
test_desktop_places(
	struct fm_app *app)
{
	gate_open();
	go_folder(app, test_fast);
	settle(app);
	app->desktop = 1;

	/* The saved places are read from their file at the first frame; the ones of the case are set after it. */
	draw_window(app);
	(void)fm_desktop_layout_set(&app->desk, "item-00.txt", 1, 1);
	(void)fm_desktop_layout_set(&app->desk, "gone.txt", 2, 2);

	gate_close();
	go_folder(app, gate_slow);
	draw_window(app);
	check("desktop: places kept while the folder is not listed", app->desk.saved_count == 2U);
	gate_open();
	settle(app);
	draw_window(app);
	check("desktop: a place of a missing file goes once listed", app->desk.saved_count == 1U);
	app->desktop = 0;
}

/* A folder's item count is asked away from the window: drawing a listing of folders makes no call on them. */
static void
test_counts(
	struct fm_app *app)
{
	char path[FM_PATH_MAX];
	char item[FM_PATH_MAX];
	struct fm_tab *tab;
	int box;
	int index;
	int sub;

	/* Three folders of one, two and three files in the slow folder. */
	for (box = 1; box <= 3; box++) {
		snprintf(path, sizeof(path), "%s/box-%d", gate_slow, box);
		make_folder(path);
		for (index = 0; index < box; index++) {
			snprintf(item, sizeof(item), "%s/%d.txt", path, index);
			make_file(item);
		}
	}

	gate_open();
	go_folder(app, test_fast);
	settle(app);
	go_folder(app, gate_slow);
	settle(app);

	/* Drawn while every call is held: the window asks nothing itself and shows no count. */
	gate_close();
	gate_reset_calls();
	draw_window(app);
	check("counts: drawing makes no call on the folders", gate_window_calls == 0U && !gate_window_waits);
	check("counts: nothing shown yet", !drawn_has("1 item") && !drawn_has("2 items") && !drawn_has("3 items"));

	/* The loop does not sleep while folders wait to be counted, and sleeps while they are. */
	tab = fm_ui_tab(app);
	check("counts: asked by the drawing", app->count_wanted_count != 0U && fm_ui_wait(app) == 0);
	tick(app, 1U);
	gate_wait_blocked();
	check("counts: one job for the folders", tab->counting != NULL && app->count_wanted_count == 0U);
	draw_window(app);
	tick(app, 1U);
	check("counts: the loop does not spin while they are counted", fm_ui_wait(app) != 0);
	check("counts: still no call by the window", gate_window_calls == 0U && !gate_window_waits);

	/* Once the folders answer, their counts are shown. */
	gate_open();
	(void)fm_work_wait(tab->counting, 5000U);
	check("counts: a finished count is not slept over", fm_ui_wait(app) == 0);
	app->dirty = 0;
	settle_counts(app);
	check("counts: the counts draw a new frame", app->dirty && tab->counting == NULL && app->count_wanted_count == 0U);
	draw_window(app);
	check("counts: shown once counted", drawn_has("1 item") && drawn_has("2 items") && drawn_has("3 items"));

	/* A folder left while its folders are counted gives the count up. */
	fm_ui_reload(app, tab);
	settle(app);
	gate_close();
	draw_window(app);
	tick(app, 1U);
	gate_wait_blocked();
	check("counts: counting again after a reading", tab->counting != NULL);
	go_folder(app, test_fast);
	check("counts: given up when the folder is left", tab->counting == NULL);
	gate_open();
	settle(app);
	settle_counts(app);

	/* A count made before hidden files were shown is not used; the folder is counted again. */
	snprintf(item, sizeof(item), "%s/box-1/.hidden", gate_slow);
	make_file(item);
	go_folder(app, gate_slow);
	settle(app);
	gate_close();
	draw_window(app);
	tick(app, 1U);
	gate_wait_blocked();
	app->show_hidden = 1;
	gate_open();
	(void)fm_work_wait(tab->counting, 5000U);
	tick(app, 1U);
	sub = find_item(app, "box-1");
	check("counts: a count under the other setting is not put in", sub >= 0 && tab->listing.entries[sub].child_count == FM_COUNT_UNKNOWN);
	draw_window(app);
	settle_counts(app);
	check("counts: counted again with hidden files", sub >= 0 && tab->listing.entries[sub].child_count == 2);
	app->show_hidden = 0;
	(void)unlink(item);

	/* A folder that cannot be counted shows nothing and is not asked again. */
	if (getuid() != 0) {
		snprintf(path, sizeof(path), "%s/box-1", gate_slow);
		(void)chmod(path, 0);
		go_folder(app, test_fast);
		settle(app);
		go_folder(app, gate_slow);
		settle(app);
		draw_window(app);
		settle_counts(app);
		sub = find_item(app, "box-1");
		check("counts: a folder that cannot be counted", sub >= 0 && tab->listing.entries[sub].child_count == FM_COUNT_NONE);
		draw_window(app);
		check("counts: not asked again", app->count_wanted_count == 0U && !drawn_has("1 item"));
		(void)chmod(path, 0755);
	}
	go_folder(app, test_fast);
	settle(app);
}

/* Ticks until nothing is counted or waits to be counted. */
static void
settle_counts(
	struct fm_app *app)
{
	int turn;

	for (turn = 0; turn < 20; turn++) {
		tick(app, 1U);
		usleep(5000U);
	}
}

/* A picture's thumbnail is looked up and opened away from the window: drawing it makes no call on the file. */
static void
test_thumbs(
	struct fm_app *app)
{
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];

	/* A folder of two pictures in the slow folder. */
	snprintf(folder, sizeof(folder), "%s/pics", gate_slow);
	make_folder(folder);
	snprintf(path, sizeof(path), "%s/a.png", folder);
	make_file(path);
	snprintf(path, sizeof(path), "%s/b.png", folder);
	make_file(path);

	gate_open();
	go_folder(app, test_fast);
	settle(app);
	go_folder(app, folder);
	settle(app);

	/* Drawn while every call is held: the window asks nothing of the files itself. */
	gate_close();
	gate_reset_calls();
	draw_window(app);
	tick(app, 1U);
	gate_wait_blocked();
	draw_window(app);
	check("thumbs: drawing and ticking make no call on the files", gate_window_calls == 0U && !gate_window_waits);
	check("thumbs: both makers look, and the loop does not spin", !fm_thumb_maker_free() && fm_ui_wait(app) != 0);
	check("thumbs: no child before the files answer", test_made == 0U);

	/* Once they answer, the files are opened by the jobs and each child's thumbnail is shown. */
	gate_open();
	settle_thumbs(app);
	check("thumbs: a child for each picture, told its time", test_made == 2U && test_made_untimed == 0U);
	check("thumbs: the thumbnails are shown", shows_thumb(app, "a.png") && shows_thumb(app, "b.png"));
	check("thumbs: the window opened and asked nothing", gate_window_calls == 0U);

	/* Kept in the cache, they are read back by the jobs with no child. */
	fm_thumb_release(app);
	gate_reset_calls();
	settle_thumbs(app);
	check("thumbs: read from the cache", test_made == 2U && shows_thumb(app, "a.png") && shows_thumb(app, "b.png"));
	check("thumbs: the window asked nothing of the cached files", gate_window_calls == 0U);

	/* A file that fails leaves a failure's record, and no child is started again for it. */
	snprintf(path, sizeof(path), "%s/bad.png", folder);
	make_file(path);
	go_folder(app, test_fast);
	settle(app);
	go_folder(app, folder);
	settle(app);
	settle_thumbs(app);
	check("thumbs: a failing picture is tried once", test_made == 3U && !shows_thumb(app, "bad.png"));
	fm_thumb_release(app);
	settle_thumbs(app);
	check("thumbs: its failure is kept", test_made == 3U && !shows_thumb(app, "bad.png") && shows_thumb(app, "a.png"));

	/* The thumbnails given up while their files are looked at leave nothing behind. */
	fm_thumb_release(app);
	gate_close();
	draw_window(app);
	tick(app, 1U);
	gate_wait_blocked();
	fm_thumb_release(app);
	check("thumbs: the makers are free after the release", fm_thumb_maker_free());
	gate_open();
	settle_thumbs(app);
	check("thumbs: looked at again", shows_thumb(app, "a.png") && shows_thumb(app, "b.png"));
	go_folder(app, test_fast);
	settle(app);
}

/* Draws and ticks until the thumbnails asked for are made. */
static void
settle_thumbs(
	struct fm_app *app)
{
	int turn;

	for (turn = 0; turn < 30; turn++) {
		draw_window(app);
		tick(app, 1U);
		usleep(5000U);
	}
}

/* Tells whether an item of the listing shown has its thumbnail. */
static int
shows_thumb(
	struct fm_app *app,
	const char *name)
{
	struct fm_tab *tab;
	int index;

	tab = fm_ui_tab(app);
	index = find_item(app, name);
	if (index < 0)
		return 0;
	return fm_thumb_get(app, tab->listing.entries[index].path, tab->listing.entries[index].modified) != NULL;
}

/* Tells the mounts that the slow folder is a server's. */
static void
mount_slow(void)
{
	struct kl_machine_mount mount;

	memset(&mount, 0, sizeof(mount));
	snprintf(mount.path, sizeof(mount.path), "%s", gate_slow);
	snprintf(mount.type, sizeof(mount.type), "userfs");
	fm_mounts_set(&mount, 1U);
}

/* A typed path or a menu's folder on a server is gone to at once, with nothing asked of it. */
static void
test_typed_moves(
	struct fm_app *app)
{
	struct fm_tab *tab;
	char path[FM_PATH_MAX];
	char home[FM_PATH_MAX];

	gate_open();
	mount_slow();
	go_folder(app, test_fast);
	settle(app);

	/* A folder that is not there on this computer is said so, and the window stays. */
	snprintf(path, sizeof(path), "%s/nothing", test_fast);
	app->message[0] = '\0';
	fm_field_set(&app->location, path);
	fm_input_location_go(app);
	tab = fm_ui_tab(app);
	check("typed: a missing folder here stays", strcmp(tab->history[tab->history_index].location.path, test_fast) == 0 && app->message[0] != '\0');

	/* One on a silent server is gone to at once. */
	gate_close();
	gate_reset_calls();
	snprintf(path, sizeof(path), "%s/nothing-there", gate_slow);
	fm_field_set(&app->location, path);
	fm_input_location_go(app);
	tab = fm_ui_tab(app);
	check("typed: a server path moves at once", strcmp(tab->history[tab->history_index].location.path, path) == 0 && !gate_window_waits);
	check("typed: the window asks nothing of it", gate_window_calls == 0U);
	gate_open();
	settle(app);
	draw_window(app);
	check("typed: the page says it can't be opened", drawn_has("This folder can't be opened."));

	/* The menu's folder of a home on the server. */
	go_folder(app, test_fast);
	settle(app);
	snprintf(home, sizeof(home), "%s", app->home);
	snprintf(app->home, sizeof(app->home), "%s", gate_slow);
	gate_close();
	gate_reset_calls();
	fm_ui_action(app, FM_ACTION_GO_DOCUMENTS);
	snprintf(path, sizeof(path), "%s/Documents", gate_slow);
	tab = fm_ui_tab(app);
	check("menu: a server folder is gone to at once", strcmp(tab->history[tab->history_index].location.path, path) == 0 && !gate_window_waits);
	check("menu: the window asks nothing of it", gate_window_calls == 0U);
	gate_open();
	settle(app);

	/* The desktop folder of that home, which its own configuration does not name, the same way. */
	go_folder(app, test_fast);
	settle(app);
	gate_close();
	gate_reset_calls();
	fm_ui_action(app, FM_ACTION_GO_DESKTOP);
	snprintf(path, sizeof(path), "%s/Desktop", gate_slow);
	tab = fm_ui_tab(app);
	check("menu: a server's desktop folder is gone to at once", strcmp(tab->history[tab->history_index].location.path, path) == 0 && !gate_window_waits);
	check("menu: the window asks nothing of the desktop folder", gate_window_calls == 0U);
	gate_open();
	settle(app);
	snprintf(app->home, sizeof(app->home), "%s", home);
	go_folder(app, test_fast);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/* Puts a path in the titlebar's field as typed, and lets the typing rest. */
static void
type_path(
	struct fm_app *app,
	const char *path)
{
	titlebar_path(app, FM_TITLEBAR_CHANGED, 0U, path);
	tick(app, 1000U);
}

/* Tells the app what the titlebar's path field did. */
static void
titlebar_path(
	struct fm_app *app,
	unsigned kind,
	uint32_t detail,
	const char *text)
{
	static struct fm_titlebar_event event;

	memset(&event, 0, sizeof(event));
	event.kind = kind;
	event.id = FM_CONTROL_PATH;
	event.detail = detail;
	snprintf(event.text, sizeof(event.text), "%s", text);
	app->now = test_now;
	fm_ui_titlebar(app, &event);
}

/* Ticks until suggestions come, or for a little while. */
static void
settle_suggestions(
	struct fm_app *app)
{
	int turn;

	for (turn = 0; turn < 60; turn++) {
		tick(app, 1U);
		if (app->suggest_count != 0)
			return;
		usleep(5000U);
	}
}

/* The path's suggestions are made away from the window, and the old ones never come late. */
static void
test_suggestions(
	struct fm_app *app)
{
	char path[FM_PATH_MAX];
	char typed[FM_PATH_MAX];

	snprintf(path, sizeof(path), "%s/sugg-x", test_fast);
	make_folder(path);
	snprintf(path, sizeof(path), "%s/sugg-a", gate_slow);
	make_folder(path);
	snprintf(path, sizeof(path), "%s/sugg-b", gate_slow);
	make_folder(path);

	gate_open();
	mount_slow();
	go_folder(app, test_fast);
	settle(app);

	/* On this computer. */
	snprintf(typed, sizeof(typed), "%s/sugg", test_fast);
	type_path(app, typed);
	settle_suggestions(app);
	check("suggest: the folders here", app->suggest_count == 1 && strcmp(app->suggest_labels[0], "sugg-x/") == 0);

	/* On a silent server: typing goes on, and the folders come once it answers. */
	gate_close();
	gate_reset_calls();
	snprintf(typed, sizeof(typed), "%s/sugg", gate_slow);
	type_path(app, typed);
	check("suggest: nothing yet from a silent server", app->suggest_count == 0 && !gate_window_waits);
	check("suggest: the window asks nothing of it", gate_window_calls == 0U);
	check("suggest: a search goes on, and the loop sleeps", app->suggesting != NULL && fm_ui_wait(app) != 0);
	gate_open();
	if (app->suggesting != NULL)
		(void)fm_work_wait(app->suggesting, 5000U);
	check("suggest: a finished search is not slept over", fm_ui_wait(app) == 0);
	app->dirty = 0;
	tick(app, 1U);
	check("suggest: shown with a new frame", app->dirty && app->suggesting == NULL);
	check("suggest: the folders come later", app->suggest_count == 2 && strcmp(app->suggest_labels[0], "sugg-a/") == 0 && strcmp(app->suggest_labels[1], "sugg-b/") == 0);
	check("suggest: each text goes on into the folder", app->suggest_count == 2 && strncmp(app->suggest_texts[0], typed, strlen(gate_slow) + 1U) == 0);

	/* Typed again before they came: the old ones are not shown. */
	gate_close();
	type_path(app, typed);
	titlebar_path(app, FM_TITLEBAR_CHANGED, 0U, test_fast);
	check("suggest: typing again drops the search", app->suggesting == NULL);
	gate_open();
	usleep(100000U);
	tick(app, 1U);
	check("suggest: typed again, the old are not shown", app->suggest_count == 0);
	titlebar_path(app, FM_TITLEBAR_DONE, KL_TEXT_CANCELLED, "");

	/* Given up with Esc before they came. */
	gate_close();
	type_path(app, typed);
	titlebar_path(app, FM_TITLEBAR_DONE, KL_TEXT_CANCELLED, typed);
	gate_open();
	usleep(100000U);
	tick(app, 1U);
	check("suggest: given up, none are shown", app->suggest_count == 0);

	/* Entered before they came. */
	gate_close();
	type_path(app, typed);
	titlebar_path(app, FM_TITLEBAR_DONE, KL_TEXT_SUBMITTED, test_fast);
	gate_open();
	usleep(100000U);
	tick(app, 1U);
	check("suggest: entered, none are shown", app->suggest_count == 0);
	settle(app);

	/* Gone elsewhere before they came. */
	gate_close();
	type_path(app, typed);
	go_folder(app, test_fast);
	gate_open();
	usleep(100000U);
	tick(app, 1U);
	check("suggest: gone elsewhere, none are shown", app->suggest_count == 0);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/* Drops one item on a folder (FM_TASK_DROP when nobody chose) and waits for the operation. */
static void
drop_one(
	struct fm_app *app,
	unsigned operation,
	const char *source,
	const char *folder)
{
	char path[FM_PATH_MAX];
	char *paths[1];
	int turn;

	snprintf(path, sizeof(path), "%s", source);
	paths[0] = path;
	app->drop_operation = operation;
	snprintf(app->drop_folder, sizeof(app->drop_folder), "%s", folder);
	fm_drop_perform(app, paths, 1U);
	for (turn = 0; turn < 200 && (app->task_count > 0 || app->collision_task != NULL); turn++) {
		tick(app, 1U);
		usleep(2000U);
	}
	check("drop: the operation finished", app->task_count == 0 && app->collision_task == NULL);
}

/* A drop nobody chose copies between a server's mount and this computer and moves inside one mount; a chosen move moves. */
static void
test_drops(
	struct fm_app *app)
{
	char source[FM_PATH_MAX];
	char folder[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	char here[FM_PATH_MAX];

	snprintf(folder, sizeof(folder), "%s/drop-in", gate_slow);
	make_folder(folder);
	snprintf(here, sizeof(here), "%s/drop-out", test_fast);
	make_folder(here);
	gate_open();
	mount_slow();
	go_folder(app, test_fast);
	settle(app);
	check("drop: both here are left to the disks", fm_mounts_same(test_fast, here) == -1);
	check("drop: one mount holds both", fm_mounts_same(gate_slow, folder) == 1);
	check("drop: a server and this computer differ", fm_mounts_same(gate_slow, here) == 0);

	/* From the server to this computer. */
	snprintf(source, sizeof(source), "%s/drop-a", gate_slow);
	make_file(source);
	drop_one(app, FM_TASK_DROP, source, here);
	snprintf(made, sizeof(made), "%s/drop-a", here);
	check("drop: from a server copies", access(source, F_OK) == 0 && access(made, F_OK) == 0);

	/* Inside the server's mount. */
	snprintf(source, sizeof(source), "%s/drop-b", gate_slow);
	make_file(source);
	drop_one(app, FM_TASK_DROP, source, folder);
	snprintf(made, sizeof(made), "%s/drop-b", folder);
	check("drop: inside one mount moves", access(source, F_OK) != 0 && access(made, F_OK) == 0);

	/* From this computer to the server. */
	snprintf(source, sizeof(source), "%s/drop-c", test_fast);
	make_file(source);
	drop_one(app, FM_TASK_DROP, source, folder);
	snprintf(made, sizeof(made), "%s/drop-c", folder);
	check("drop: to a server copies", access(source, F_OK) == 0 && access(made, F_OK) == 0);

	/* Both on this computer: as before, a move on one disk. */
	snprintf(source, sizeof(source), "%s/drop-d", test_fast);
	make_file(source);
	drop_one(app, FM_TASK_DROP, source, here);
	snprintf(made, sizeof(made), "%s/drop-d", here);
	check("drop: on this computer's disk moves", access(source, F_OK) != 0 && access(made, F_OK) == 0);

	/* On a link in the server's mount that leads to another file system: the mounts cannot tell, and the item is copied. */
	snprintf(made, sizeof(made), "%s/drop-far", test_fast);
	make_folder(made);
	snprintf(test_far, sizeof(test_far), "%s/drop-link", gate_slow);
	check("drop: a link to another file system", symlink(made, test_far) == 0);
	check("drop: the mounts take the link for the server's", fm_mounts_same(gate_slow, test_far) == 1);
	snprintf(source, sizeof(source), "%s/drop-e", gate_slow);
	make_file(source);
	drop_one(app, FM_TASK_DROP, source, test_far);
	snprintf(made, sizeof(made), "%s/drop-far/drop-e", test_fast);
	check("drop: through a link to another file system arrives", access(made, F_OK) == 0);
	check("drop: through a link to another file system copies", access(source, F_OK) == 0);
	test_far[0] = '\0';

	/* "Move Here" chosen from a server to this computer, and back: the item moves. */
	snprintf(source, sizeof(source), "%s/drop-m", gate_slow);
	make_file(source);
	drop_one(app, FM_TASK_MOVE, source, here);
	snprintf(made, sizeof(made), "%s/drop-m", here);
	check("drop: a chosen move from a server moves", access(source, F_OK) != 0 && access(made, F_OK) == 0);
	snprintf(source, sizeof(source), "%s/drop-n", test_fast);
	make_file(source);
	drop_one(app, FM_TASK_MOVE, source, folder);
	snprintf(made, sizeof(made), "%s/drop-n", folder);
	check("drop: a chosen move to a server moves", access(source, F_OK) != 0 && access(made, F_OK) == 0);

	go_folder(app, test_fast);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/*
 * A copy replacing an item on a server's mount for good (no trash), cancelled
 * once the copy is made and before it takes the name: the old item stays and
 * no part of the copy is left on the server.
 */
static void
test_replace_server(void)
{
	struct fm_task *task;
	DIR *directory;
	struct dirent *entry;
	const char *home;
	const char *data;
	char kept[FM_PATH_MAX];
	char kept_data[FM_PATH_MAX];
	char source[FM_PATH_MAX];
	char folder[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	char *paths[1];
	size_t index;
	int copied;
	int entries;
	int more;

	/* The old item on the server, a new one of its name here. */
	gate_open();
	mount_slow();
	snprintf(folder, sizeof(folder), "%s/replace-in", gate_slow);
	make_folder(folder);
	snprintf(made, sizeof(made), "%s/replace-f", folder);
	make_lines(made, 100);
	snprintf(source, sizeof(source), "%s/replace-f", test_fast);
	make_file(source);

	/* Without a trash (HOME leads nowhere) the item is replaced for good. */
	home = getenv("HOME");
	data = getenv("XDG_DATA_HOME");
	snprintf(kept, sizeof(kept), "%s", home != NULL ? home : "");
	snprintf(kept_data, sizeof(kept_data), "%s", data != NULL ? data : "");
	setenv("HOME", "", 1);
	unsetenv("XDG_DATA_HOME");
	paths[0] = source;
	task = fm_task_new(FM_TASK_COPY, paths, 1U, folder);
	if (task == NULL)
		exit(2);
	task->collisions[0] = FM_COLLISION_REPLACE_FOREVER;

	/* Until the copy is made, and no step more. */
	copied = 0;
	more = 1;
	while (more != 0 && copied == 0) {
		more = fm_task_step(task, 0U);
		for (index = 0; index < task->step_count; index++) {
			if (task->steps[index].kind == FM_STEP_COPY && task->steps[index].done != 0)
				copied = 1;
		}
	}
	check("replace on a server: the copy is made", copied != 0 && more != 0);
	fm_task_cancel(task);
	setenv("HOME", kept, 1);
	if (data != NULL)
		setenv("XDG_DATA_HOME", kept_data, 1);

	/* Only the old item is there. */
	entries = 0;
	directory = opendir(folder);
	while (directory != NULL) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
			entries++;
	}
	if (directory != NULL)
		closedir(directory);
	check("replace on a server: the old item stays", file_size(made) == 100);
	check("replace on a server: no part of the copy is left", entries == 1);
	fm_task_free(task);
	fm_mounts_set(NULL, 0U);
}

/* Lets the window's own calls on the slow folder go on (and be counted) while the gate holds the others. */
static void
gate_pass_window(
	int pass)
{
	pthread_mutex_lock(&gate_lock);
	gate_window_passes = pass;
	pthread_mutex_unlock(&gate_lock);
}

/*
 * A drop from a folder that does not answer: what follows the drop is done
 * away from the window, which asks the folder nothing while it waits.
 */
static void
test_drop_silent(
	struct fm_app *app)
{
	char source[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	char words[512];
	char *paths[1];
	struct fm_tab *tab;
	int turn;

	snprintf(source, sizeof(source), "%s/drop-s", gate_slow);
	snprintf(here, sizeof(here), "%s/drop-silent", test_fast);
	snprintf(made, sizeof(made), "%s/drop-s", here);
	make_folder(here);
	gate_open();
	make_file(source);
	go_folder(app, test_fast);
	settle(app);

	/* The mounts untold, as for the desktop's icons: the operation learns the file systems itself.  The drop may ask. */
	gate_close();
	gate_pass_window(1);
	paths[0] = source;
	app->drop_operation = FM_TASK_DROP;
	snprintf(app->drop_folder, sizeof(app->drop_folder), "%s", here);
	fm_drop_perform(app, paths, 1U);

	/* The ticks that follow ask nothing of the folder, and the operation waits. */
	gate_reset_calls();
	for (turn = 0; turn < 5; turn++) {
		tick(app, 200U);
		usleep(20000U);
	}
	draw_window(app);
	check("silent drop: the window's thread makes no call on the folder", gate_window_calls == 0U);
	check("silent drop: the operation waits for its names", app->task_count == 0 && app->collision_look != NULL && app->dialog == FM_DIALOG_NONE);
	words[0] = '\0';
	if (app->collision_task != NULL)
		fm_task_text(app->collision_task, words, sizeof(words));
	check("silent drop: the row says what it does", strstr(words, "Moving") != NULL);

	/* The window goes on elsewhere while it waits. */
	go_folder(app, here);
	settle(app);
	tab = fm_ui_tab(app);
	check("silent drop: another folder is listed meanwhile", tab->listed && tab->listing.count == 0U);

	/* The folder answers, and the file arrives. */
	gate_pass_window(0);
	gate_open();
	for (turn = 0; turn < 200 && (app->task_count > 0 || app->collision_task != NULL); turn++) {
		tick(app, 1U);
		usleep(2000U);
	}
	check("silent drop: the operation finished", app->task_count == 0 && app->collision_task == NULL);
	check("silent drop: the file arrived", access(made, F_OK) == 0 && access(source, F_OK) != 0);
	go_folder(app, test_fast);
	settle(app);
}

/* Lets this many reads of the file copied from the slow folder through, then holds the next one. */
static void
read_hold(
	int let)
{
	pthread_mutex_lock(&gate_lock);
	gate_read_fd = -1;
	gate_reads_let = let;
	gate_read_fail = 0;
	pthread_mutex_unlock(&gate_lock);
}

/* Waits until a read is held. */
static void
read_wait_held(void)
{
	struct timespec until;
	int error;

	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += 5;
	pthread_mutex_lock(&gate_lock);
	error = 0;
	while (gate_read_held == 0 && error == 0)
		error = pthread_cond_timedwait(&gate_change, &gate_lock, &until);
	pthread_mutex_unlock(&gate_lock);
	check("a copy stands at a held read", error == 0);
}

/* Lets the held read go on, or fail as when a server stops answering. */
static void
read_let_go(
	int fail)
{
	pthread_mutex_lock(&gate_lock);
	gate_read_fail = fail;
	gate_reads_let = -1;
	pthread_cond_broadcast(&gate_change);
	pthread_mutex_unlock(&gate_lock);
}

/* Lets the held read go on after a moment, for a window that waits at it. */
static void *
read_let_go_later(
	void *argument)
{
	UNUSED_PARAMETER(argument);

	/* Long enough for the window to have told the operation to stop. */
	usleep(300000U);
	read_let_go(0);
	return NULL;
}

/* Drops one path on a folder, as a move by default, without waiting for it. */
static void
drop_start(
	struct fm_app *app,
	const char *source,
	const char *folder)
{
	char path[FM_PATH_MAX];
	char *paths[1];

	snprintf(path, sizeof(path), "%s", source);
	paths[0] = path;
	app->drop_operation = FM_TASK_DROP;
	snprintf(app->drop_folder, sizeof(app->drop_folder), "%s", folder);
	fm_drop_perform(app, paths, 1U);
}

/* Ticks until every operation ended. */
static void
drop_finish(
	struct fm_app *app)
{
	int turn;

	for (turn = 0; turn < 1000 && (app->task_count > 0 || app->collision_task != NULL); turn++) {
		tick(app, 1U);
		usleep(2000U);
	}
	check("the operations finished", app->task_count == 0 && app->collision_task == NULL);
}

/* Returns a file's size, or -1 when it is not there; past the gate, so the test's own looks are not counted. */
static long
file_size(
	const char *path)
{
	struct stat status;

	if (__real_stat(path, &status) != 0)
		return -1;
	return (long)status.st_size;
}

/* A copy from a server stopped or failed half way leaves the source, and what it was replacing, as they were. */
static void
test_drop_stops(
	struct fm_app *app)
{
	char source[FM_PATH_MAX];
	char small[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	char made_small[FM_PATH_MAX];
	char up[FM_PATH_MAX];
	char up_folder[FM_PATH_MAX];
	int recorded;
	long half;

	snprintf(source, sizeof(source), "%s/stop-big", gate_slow);
	snprintf(small, sizeof(small), "%s/stop-small", gate_slow);
	snprintf(here, sizeof(here), "%s/stop-here", test_fast);
	snprintf(made, sizeof(made), "%s/stop-big", here);
	snprintf(made_small, sizeof(made_small), "%s/stop-small", here);
	make_folder(here);
	gate_open();
	make_lines(source, TEST_BIG);
	make_lines(small, TEST_OLD);
	mount_slow();
	go_folder(app, test_fast);
	settle(app);

	/* Cancelled while a read is held: the row stays until the call returns, then the half copy goes. */
	read_hold(1);
	drop_start(app, source, here);
	tick(app, 1U);
	read_wait_held();
	half = file_size(made);
	check("cancel: the copy is part way", half > 0 && half < TEST_BIG);
	drop_start(app, small, here);
	tick(app, 200U);
	check("cancel: the second waits its turn", app->task_count == 2 && app->tasks[1]->work == NULL);
	gate_reset_calls();
	fm_action_cancel_task(app, 0);
	tick(app, 200U);
	check("cancel: the row stays while the call is out", app->task_count == 2);
	usleep(100000U);
	read_let_go(0);
	drop_finish(app);
	check("cancel: no half copy stays", file_size(made) == -1);
	check("cancel: the source stays", file_size(source) == TEST_BIG);
	check("cancel: the next operation runs after", file_size(made_small) == TEST_OLD);
	check("cancel: the window's thread makes no call on the folder", gate_window_calls == 0U);

	/* Replacing, then cancelled: the replaced item comes back. */
	make_lines(made, TEST_OLD);
	read_hold(1);
	drop_start(app, source, here);
	check("replace: asked about the taken name", app->dialog == FM_DIALOG_COLLISION);
	fm_action_collision(app, FM_COLLISION_REPLACE);
	tick(app, 1U);
	read_wait_held();
	check("replace: the new copy is being made", file_size(made) != TEST_OLD);
	gate_reset_calls();
	fm_action_cancel_task(app, 0);
	usleep(100000U);
	read_let_go(0);
	drop_finish(app);
	check("replace: cancelled, the old item is back", file_size(made) == TEST_OLD);
	check("replace: cancelled, the source stays", file_size(source) == TEST_BIG);
	check("replace: cancelled without the window asking", gate_window_calls == 0U);

	/* The server stops answering half way: the same. */
	read_hold(1);
	drop_start(app, source, here);
	fm_action_collision(app, FM_COLLISION_REPLACE);
	tick(app, 1U);
	read_wait_held();
	read_let_go(1);
	drop_finish(app);
	check("failure: the old item is back", file_size(made) == TEST_OLD);
	check("failure: the source stays", file_size(source) == TEST_BIG);

	/* Carried through, the copy is recorded and Undo puts the replaced item back. */
	recorded = app->undo.undo_count;
	drop_start(app, source, here);
	fm_action_collision(app, FM_COLLISION_REPLACE);
	drop_finish(app);
	check("replace: the new item arrives", file_size(made) == TEST_BIG && file_size(source) == TEST_BIG);
	check("replace: the copy can be undone", app->undo.undo_count == recorded + 1);
	fm_action_undo(app, 0);
	drop_finish(app);
	check("replace: undone, the old item is back", file_size(made) == TEST_OLD);

	/* To the server: whether the copy can be undone is asked by the job, not the window. */
	snprintf(up, sizeof(up), "%s/stop-up", test_fast);
	snprintf(up_folder, sizeof(up_folder), "%s/stop-up-in", gate_slow);
	make_folder(up_folder);
	make_lines(up, TEST_OLD);
	recorded = app->undo.undo_count;
	drop_start(app, up, up_folder);
	gate_reset_calls();
	drop_finish(app);
	check("up: the window's thread makes no call on the folder", gate_window_calls == 0U);
	check("up: the copy can be undone", app->undo.undo_count == recorded + 1);

	go_folder(app, test_fast);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/* Closing the window while a copy replaces an item: the operation is stopped and waited for, and the item comes back. */
static void
test_release_copying(
	struct kl_text *text)
{
	static struct fm_app app;
	char source[FM_PATH_MAX];
	char small[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	char made_small[FM_PATH_MAX];
	pthread_t releaser;

	snprintf(source, sizeof(source), "%s/close-big", gate_slow);
	snprintf(small, sizeof(small), "%s/close-small", gate_slow);
	snprintf(here, sizeof(here), "%s/close-here", test_fast);
	snprintf(made, sizeof(made), "%s/close-big", here);
	snprintf(made_small, sizeof(made_small), "%s/close-small", here);
	make_folder(here);
	gate_open();
	make_lines(source, TEST_BIG);
	make_lines(small, TEST_OLD);
	make_lines(made, TEST_OLD);
	mount_slow();
	start_app(&app, text, test_fast);
	settle(&app);

	read_hold(1);
	drop_start(&app, source, here);
	fm_action_collision(&app, FM_COLLISION_REPLACE);
	tick(&app, 1U);
	read_wait_held();
	drop_start(&app, small, here);
	gate_reset_calls();
	pthread_create(&releaser, NULL, read_let_go_later, NULL);
	fm_app_release(&app);
	pthread_join(releaser, NULL);
	check("close: the old item is back", file_size(made) == TEST_OLD);
	check("close: the source stays", file_size(source) == TEST_BIG);
	check("close: the queued operation does not start", file_size(made_small) == -1 && file_size(small) == TEST_OLD);
	check("close: the window's thread makes no call on the folder", gate_window_calls == 0U);
	fm_mounts_set(NULL, 0U);
}

/* Gives the time in milliseconds, to see how long the window was held. */
static uint64_t
milliseconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Ticks until the question about a taken name is shown; 1 when it came. */
static int
wait_question(
	struct fm_app *app)
{
	int turn;

	for (turn = 0; turn < 500; turn++) {
		tick(app, 1U);
		if (app->dialog == FM_DIALOG_COLLISION)
			return 1;
		usleep(2000U);
	}
	return 0;
}

/* Tells whether the question shown is about the source of a name. */
static int
asked_about(
	const struct fm_app *app,
	const char *name)
{
	const char *slash;

	if (app->dialog != FM_DIALOG_COLLISION || app->collision_task == NULL)
		return 0;
	slash = strrchr(app->collision_task->sources[app->collision_index], '/');
	return slash != NULL && strcmp(slash + 1, name) == 0;
}

/*
 * A drop from a folder that does not answer onto one that has the same
 * names: the names are looked at away from the window, which asks the folder
 * nothing, and the question comes once the folder answers.  A second drop
 * made meanwhile is asked about after it.
 */
static void
test_drop_names(
	struct fm_app *app)
{
	char source[FM_PATH_MAX];
	char second[FM_PATH_MAX];
	char third[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	char made_second[FM_PATH_MAX];
	char made_third[FM_PATH_MAX];
	uint64_t began;
	uint64_t spent;
	int came;
	int turn;

	snprintf(source, sizeof(source), "%s/names-a", gate_slow);
	snprintf(second, sizeof(second), "%s/names-b", gate_slow);
	snprintf(third, sizeof(third), "%s/names-c", gate_slow);
	snprintf(here, sizeof(here), "%s/names-here", test_fast);
	snprintf(made, sizeof(made), "%s/names-a", here);
	snprintf(made_second, sizeof(made_second), "%s/names-b", here);
	snprintf(made_third, sizeof(made_third), "%s/names-c", here);
	make_folder(here);
	gate_open();
	make_lines(source, TEST_BIG);
	make_lines(second, TEST_BIG);
	make_lines(third, TEST_BIG);
	make_lines(made, TEST_OLD);
	make_lines(made_second, TEST_OLD);
	make_lines(made_third, TEST_OLD);
	mount_slow();
	go_folder(app, test_fast);
	settle(app);
	tick(app, 20000U);
	settle(app);

	/* The drop returns at once, and the second one is taken while the first is looked at. */
	gate_close();
	gate_reset_calls();
	began = milliseconds();
	drop_start(app, source, here);
	spent = milliseconds() - began;
	check("names drop: the drop returns at once", spent < 100U);
	check("names drop: no question while the folder is silent", app->dialog == FM_DIALOG_NONE);
	drop_start(app, second, here);
	for (turn = 0; turn < 5; turn++) {
		tick(app, 20U);
		usleep(10000U);
	}
	draw_window(app);
	check("names drop: the status says what it does", drawn_contains("Copying") || drawn_contains("Moving"));
	check("names drop: the window's thread makes no call on the folder", gate_window_calls == 0U);
	check("names drop: still no question", app->dialog == FM_DIALOG_NONE);

	/* The folder answers: the first is asked about, and its card is drawn without asking it. */
	gate_open();
	came = wait_question(app);
	check("names drop: the question comes", came && asked_about(app, "names-a"));
	gate_close();
	gate_reset_calls();
	draw_window(app);
	check("names drop: the card names the item", drawn_contains("names-a"));
	check("names drop: the card is drawn without the folder", gate_window_calls == 0U);

	/* Another operation while the question is up is refused. */
	drop_start(app, third, here);
	check("names drop: an operation during the question is refused", asked_about(app, "names-a") && strstr(app->message, "Answer the question") != NULL);

	/* Answered while the folder is silent again: the card closes at once. */
	began = milliseconds();
	fm_action_collision(app, FM_COLLISION_REPLACE);
	spent = milliseconds() - began;
	check("names drop: the answer returns at once", spent < 100U);
	check("names drop: the answer is made without the window asking", gate_window_calls == 0U);

	/* The second is asked about after the first. */
	gate_open();
	came = wait_question(app);
	check("names drop: the second is asked about in turn", came && asked_about(app, "names-b"));
	fm_action_collision(app, FM_COLLISION_REPLACE);
	drop_finish(app);
	check("names drop: the first arrives", file_size(made) == TEST_BIG);
	check("names drop: the second arrives", file_size(made_second) == TEST_BIG);
	check("names drop: the refused one is left alone", file_size(made_third) == TEST_OLD && file_size(third) == TEST_BIG);

	go_folder(app, test_fast);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/* Two folders of one name merged: the folder's names are read away from the window, then asked about in turn. */
static void
test_names_merge(
	struct fm_app *app)
{
	char source[FM_PATH_MAX];
	char inner[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char folder[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	uint64_t began;
	uint64_t spent;
	int came;

	snprintf(source, sizeof(source), "%s/names-dir", gate_slow);
	snprintf(inner, sizeof(inner), "%s/names-dir/inner", gate_slow);
	snprintf(here, sizeof(here), "%s/names-merge", test_fast);
	snprintf(folder, sizeof(folder), "%s/names-merge/names-dir", test_fast);
	snprintf(made, sizeof(made), "%s/names-merge/names-dir/inner", test_fast);
	make_folder(here);
	make_folder(folder);
	gate_open();
	make_folder(source);
	make_lines(inner, TEST_BIG);
	make_lines(made, TEST_OLD);
	mount_slow();
	go_folder(app, test_fast);
	settle(app);

	drop_start(app, source, here);
	came = wait_question(app);
	check("merge: the folder is asked about", came && asked_about(app, "names-dir"));

	gate_close();
	gate_reset_calls();
	began = milliseconds();
	fm_action_collision(app, FM_COLLISION_MERGE);
	spent = milliseconds() - began;
	check("merge: the answer returns at once", spent < 100U);
	check("merge: the card closes meanwhile", app->dialog == FM_DIALOG_NONE);
	check("merge: the folder is read without the window asking", gate_window_calls == 0U);

	gate_open();
	came = wait_question(app);
	check("merge: the name inside is asked about", came && asked_about(app, "inner"));
	fm_action_collision(app, FM_COLLISION_REPLACE);
	drop_finish(app);
	check("merge: the item inside arrives", file_size(made) == TEST_BIG);

	go_folder(app, test_fast);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/* A cut pasted onto a taken name: Esc keeps the clipboard, an answer empties it. */
static void
test_cut_names(
	struct fm_app *app)
{
	char source[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	char *paths[1];
	char **kept;
	unsigned mode;
	size_t count;
	int came;
	int error;

	snprintf(source, sizeof(source), "%s/names-cut", gate_slow);
	snprintf(here, sizeof(here), "%s/names-paste", test_fast);
	snprintf(made, sizeof(made), "%s/names-paste/names-cut", test_fast);
	make_folder(here);
	gate_open();
	make_lines(source, TEST_BIG);
	make_lines(made, TEST_OLD);
	mount_slow();
	go_folder(app, here);
	settle(app);
	paths[0] = source;

	error = fm_clip_set(FM_CLIP_CUT, paths, 1U);
	check("cut: on the clipboard", error == 0);
	fm_action_paste(app);
	came = wait_question(app);
	check("cut: asked about the taken name", came && asked_about(app, "names-cut"));
	fm_action_collision_cancel(app);
	error = fm_clip_get(&mode, &kept, &count);
	check("cut: Esc keeps the clipboard", error == 0 && mode == FM_CLIP_CUT && count == 1U);
	fm_paths_free(kept, count);

	fm_action_paste(app);
	came = wait_question(app);
	check("cut: asked again", came);
	fm_action_collision(app, FM_COLLISION_REPLACE);
	drop_finish(app);
	error = fm_clip_get(&mode, &kept, &count);
	check("cut: the clipboard is emptied once queued", error == 0 && mode == FM_CLIP_NONE);
	fm_paths_free(kept, count);
	check("cut: the item arrives", file_size(made) == TEST_BIG);

	go_folder(app, test_fast);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/* Puts one path on the clipboard, to be copied or cut. */
static void
clipboard_put(
	unsigned mode,
	const char *source)
{
	char path[FM_PATH_MAX];
	char *paths[1];
	int error;

	snprintf(path, sizeof(path), "%s", source);
	paths[0] = path;
	error = fm_clip_set(mode, paths, 1U);
	check("clipboard: written", error == 0);
}

/* Tells whether the clipboard holds one path, in a mode. */
static int
clipboard_holds(
	unsigned mode,
	const char *source)
{
	char **kept;
	unsigned read;
	size_t count;
	int error;
	int holds;

	error = fm_clip_get(&read, &kept, &count);
	holds = error == 0 && read == mode && count == 1U && strcmp(kept[0], source) == 0;
	fm_paths_free(kept, count);
	return holds;
}

/*
 * A cut pasted while its folder is silent, then pasted again: the second
 * paste is refused whether the first is looked at, waits its turn or asks,
 * and the clipboard is emptied only while it still holds that cut.
 */
static void
test_cut_twice(
	struct fm_app *app)
{
	char source[FM_PATH_MAX];
	char waiting[FM_PATH_MAX];
	char asked[FM_PATH_MAX];
	char copied[FM_PATH_MAX];
	char other[FM_PATH_MAX];
	char later[FM_PATH_MAX];
	char dropped[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	char made_waiting[FM_PATH_MAX];
	char made_asked[FM_PATH_MAX];
	int recorded;
	int came;

	snprintf(source, sizeof(source), "%s/twice-cut", gate_slow);
	snprintf(waiting, sizeof(waiting), "%s/twice-wait", gate_slow);
	snprintf(asked, sizeof(asked), "%s/twice-ask", gate_slow);
	snprintf(dropped, sizeof(dropped), "%s/twice-drop", gate_slow);
	snprintf(copied, sizeof(copied), "%s/a.txt", test_fast);
	snprintf(here, sizeof(here), "%s/twice-in", test_fast);
	snprintf(made, sizeof(made), "%s/twice-cut", here);
	snprintf(made_waiting, sizeof(made_waiting), "%s/twice-wait", here);
	snprintf(made_asked, sizeof(made_asked), "%s/twice-ask", here);
	make_folder(here);
	gate_open();
	make_lines(source, TEST_BIG);
	make_lines(waiting, TEST_BIG);
	make_lines(asked, TEST_BIG);
	make_lines(dropped, TEST_BIG);
	mount_slow();
	go_folder(app, here);
	settle(app);

	/* Pasted again while the first is looked at. */
	recorded = app->undo.undo_count;
	clipboard_put(FM_CLIP_CUT, source);
	gate_close();
	fm_action_paste(app);
	app->message[0] = '\0';
	fm_action_paste(app);
	check("twice: a paste while the first is looked at is refused", app->task_count == 0 && app->collision_task != NULL && strstr(app->message, "already being moved") != NULL);
	app->message[0] = '\0';
	gate_open();
	drop_finish(app);
	check("twice: moved once", file_size(made) == TEST_BIG && file_size(source) == -1 && app->undo.undo_count == recorded + 1);
	check("twice: nothing failed", strstr(app->message, "Couldn't") == NULL);
	check("twice: the clipboard is emptied", !clipboard_holds(FM_CLIP_CUT, source));

	/* Pasted again while it waits its turn behind a drop being looked at. */
	gate_close();
	drop_start(app, dropped, here);
	clipboard_put(FM_CLIP_CUT, waiting);
	fm_action_paste(app);
	app->message[0] = '\0';
	fm_action_paste(app);
	check("twice: a paste while the first waits its turn is refused", app->task_count == 1 && strstr(app->message, "already being moved") != NULL);
	app->message[0] = '\0';
	gate_open();
	drop_finish(app);
	check("twice: the waiting one is moved once", file_size(made_waiting) == TEST_BIG && file_size(waiting) == -1);
	check("twice: nothing failed after the wait", strstr(app->message, "Couldn't") == NULL);

	/* Pasted again while the card asks; after Esc the paste is taken again. */
	make_lines(made_asked, TEST_OLD);
	clipboard_put(FM_CLIP_CUT, asked);
	fm_action_paste(app);
	came = wait_question(app);
	check("twice: asked about the taken name", came && asked_about(app, "twice-ask"));
	app->message[0] = '\0';
	fm_action_paste(app);
	check("twice: a paste while the card asks is refused", asked_about(app, "twice-ask") && strstr(app->message, "already being moved") != NULL);
	fm_action_collision_cancel(app);
	fm_action_paste(app);
	came = wait_question(app);
	check("twice: after Esc the paste is taken again", came && asked_about(app, "twice-ask"));
	fm_action_collision(app, FM_COLLISION_REPLACE);
	drop_finish(app);
	check("twice: the asked one arrives", file_size(made_asked) == TEST_BIG);

	/* Something else copied while the names are looked at stays on the clipboard. */
	snprintf(other, sizeof(other), "%s/twice-copy-while", gate_slow);
	gate_open();
	make_lines(other, TEST_BIG);
	clipboard_put(FM_CLIP_CUT, other);
	gate_close();
	fm_action_paste(app);
	clipboard_put(FM_CLIP_COPY, copied);
	gate_open();
	drop_finish(app);
	check("copy while looked at: the clipboard keeps the copy", clipboard_holds(FM_CLIP_COPY, copied));

	/* Another cut made while the names are looked at stays on the clipboard. */
	snprintf(later, sizeof(later), "%s/twice-cut-while", gate_slow);
	gate_open();
	make_lines(later, TEST_BIG);
	clipboard_put(FM_CLIP_CUT, later);
	gate_close();
	fm_action_paste(app);
	clipboard_put(FM_CLIP_CUT, copied);
	gate_open();
	drop_finish(app);
	check("cut while looked at: the clipboard keeps the other cut", clipboard_holds(FM_CLIP_CUT, copied));

	go_folder(app, test_fast);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/* Lets the held calls go on after a moment, for a window that waits for them. */
static void *
gate_open_soon(
	void *argument)
{
	UNUSED_PARAMETER(argument);

	usleep(300000U);
	gate_open();
	return NULL;
}

/* Closing the window while the names are looked at: nothing is moved, and nothing is left behind. */
static void
test_release_looking(
	struct kl_text *text)
{
	static struct fm_app app;
	char source[FM_PATH_MAX];
	char second[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	pthread_t opener;

	snprintf(source, sizeof(source), "%s/names-x", gate_slow);
	snprintf(second, sizeof(second), "%s/names-y", gate_slow);
	snprintf(here, sizeof(here), "%s/names-close", test_fast);
	snprintf(made, sizeof(made), "%s/names-close/names-x", test_fast);
	make_folder(here);
	gate_open();
	make_lines(source, TEST_BIG);
	make_lines(second, TEST_BIG);
	make_lines(made, TEST_OLD);
	mount_slow();
	start_app(&app, text, test_fast);
	settle(&app);

	gate_close();
	drop_start(&app, source, here);
	drop_start(&app, second, here);
	gate_reset_calls();
	pthread_create(&opener, NULL, gate_open_soon, NULL);
	fm_app_release(&app);
	pthread_join(opener, NULL);
	check("close looking: the old item stays", file_size(made) == TEST_OLD);
	check("close looking: the sources stay", file_size(source) == TEST_BIG && file_size(second) == TEST_BIG);
	check("close looking: the window's thread makes no call on the folder", gate_window_calls == 0U);
	fm_mounts_set(NULL, 0U);
}

/* Drops one source on a folder that has its name, and waits for the question about it. */
static void
change_drop(
	struct fm_app *app,
	const char *source,
	const char *here)
{
	int came;

	drop_start(app, source, here);
	came = wait_question(app);
	check("change: asked about the taken name", came);
}

/*
 * The other side changes while the card asks about a taken name: what the
 * answer then meets is not lost.  What is replaced can be brought back, a
 * source that went leaves the destination alone, and a name taken in the
 * meantime is not written over.
 */
static void
test_drop_changes(
	struct fm_app *app)
{
	char folder_source[FM_PATH_MAX];
	char gone_source[FM_PATH_MAX];
	char lost_source[FM_PATH_MAX];
	char lost_aside[FM_PATH_MAX];
	char tree[FM_PATH_MAX];
	char tree_inner[FM_PATH_MAX];
	char first[FM_PATH_MAX];
	char second[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	char made_inner[FM_PATH_MAX];
	char aside[FM_PATH_MAX];
	char kept[FM_PATH_MAX];
	char *paths[2];
	int recorded;
	int came;
	int error;

	snprintf(here, sizeof(here), "%s/change-here", test_fast);
	make_folder(here);
	gate_open();
	mount_slow();
	go_folder(app, test_fast);
	settle(app);

	/* The file asked about becomes a folder with a file in it: Replace keeps the folder where Undo finds it. */
	snprintf(folder_source, sizeof(folder_source), "%s/change-a", gate_slow);
	snprintf(made, sizeof(made), "%s/change-here/change-a", test_fast);
	snprintf(made_inner, sizeof(made_inner), "%s/change-here/change-a/inner", test_fast);
	snprintf(aside, sizeof(aside), "%s/change-here/change-a.aside", test_fast);
	make_lines(folder_source, TEST_BIG);
	make_lines(made, TEST_OLD);
	change_drop(app, folder_source, here);
	error = rename(made, aside);
	check("change: the file is moved away", error == 0);
	make_folder(made);
	make_lines(made_inner, TEST_OLD);
	recorded = app->undo.undo_count;
	fm_action_collision(app, FM_COLLISION_REPLACE);
	drop_finish(app);
	check("folder in the way: the source arrives", file_size(made) == TEST_BIG);
	check("folder in the way: it can be undone", app->undo.undo_count == recorded + 1);
	fm_action_undo(app, 0);
	drop_finish(app);
	check("folder in the way: undone, the folder and its file are back", file_size(made_inner) == TEST_OLD);
	check("folder in the way: the source stays", file_size(folder_source) == TEST_BIG);

	/* The item asked about goes: Replace puts the source under its name. */
	snprintf(gone_source, sizeof(gone_source), "%s/change-b", gate_slow);
	snprintf(made, sizeof(made), "%s/change-here/change-b", test_fast);
	snprintf(aside, sizeof(aside), "%s/change-here/change-b.aside", test_fast);
	make_lines(gone_source, TEST_BIG);
	make_lines(made, TEST_OLD);
	change_drop(app, gone_source, here);
	error = rename(made, aside);
	check("change: the item is moved away", error == 0);
	fm_action_collision(app, FM_COLLISION_REPLACE);
	drop_finish(app);
	check("item gone: the source arrives under its name", file_size(made) == TEST_BIG);
	check("item gone: what was moved away is untouched", file_size(aside) == TEST_OLD);

	/* The source goes: Replace leaves the destination as it is. */
	snprintf(lost_source, sizeof(lost_source), "%s/change-c", gate_slow);
	snprintf(lost_aside, sizeof(lost_aside), "%s/change-c.aside", gate_slow);
	snprintf(made, sizeof(made), "%s/change-here/change-c", test_fast);
	make_lines(lost_source, TEST_BIG);
	make_lines(made, TEST_OLD);
	change_drop(app, lost_source, here);
	error = rename(lost_source, lost_aside);
	check("change: the source is moved away", error == 0);
	recorded = app->undo.undo_count;
	app->message[0] = '\0';
	fm_action_collision(app, FM_COLLISION_REPLACE);
	drop_finish(app);
	check("source gone: the destination keeps its item", file_size(made) == TEST_OLD);
	check("source gone: the window says it could not", strstr(app->message, "Couldn't") != NULL);
	check("source gone: nothing to undo", app->undo.undo_count == recorded);

	/* A folder offered a merge becomes a file: Merge keeps both. */
	snprintf(tree, sizeof(tree), "%s/change-d", gate_slow);
	snprintf(tree_inner, sizeof(tree_inner), "%s/change-d/inner", gate_slow);
	snprintf(made, sizeof(made), "%s/change-here/change-d", test_fast);
	snprintf(made_inner, sizeof(made_inner), "%s/change-here/change-d/inner", test_fast);
	snprintf(aside, sizeof(aside), "%s/change-here/change-d.aside", test_fast);
	snprintf(kept, sizeof(kept), "%s/change-here/change-d 2/inner", test_fast);
	make_folder(tree);
	make_lines(tree_inner, TEST_BIG);
	make_folder(made);
	make_lines(made_inner, TEST_OLD);
	change_drop(app, tree, here);
	error = rename(made, aside);
	check("change: the folder is moved away", error == 0);
	make_lines(made, TEST_OLD);
	fm_action_collision(app, FM_COLLISION_MERGE);
	drop_finish(app);
	check("merge onto a file: the file is left alone", file_size(made) == TEST_OLD);
	check("merge onto a file: the folder arrives under another name", file_size(kept) == TEST_BIG);

	/* A name free when looked at is taken while the card asks about another: it is asked about, not written over. */
	snprintf(first, sizeof(first), "%s/change-p", gate_slow);
	snprintf(second, sizeof(second), "%s/change-q", gate_slow);
	snprintf(made, sizeof(made), "%s/change-here/change-p", test_fast);
	snprintf(made_inner, sizeof(made_inner), "%s/change-here/change-q", test_fast);
	make_lines(first, TEST_BIG);
	make_lines(second, TEST_BIG);
	make_lines(made, TEST_OLD);
	paths[0] = first;
	paths[1] = second;
	app->drop_operation = FM_TASK_DROP;
	snprintf(app->drop_folder, sizeof(app->drop_folder), "%s", here);
	fm_drop_perform(app, paths, 2U);
	came = wait_question(app);
	check("taken during the card: the first is asked about", came && asked_about(app, "change-p"));
	make_lines(made_inner, TEST_OLD);
	fm_action_collision(app, FM_COLLISION_REPLACE);
	came = wait_question(app);
	check("taken during the card: the new name is asked about", came && asked_about(app, "change-q"));
	fm_action_collision(app, FM_COLLISION_SKIP);
	drop_finish(app);
	check("taken during the card: the answered one arrives", file_size(made) == TEST_BIG);
	check("taken during the card: the new item is left alone", file_size(made_inner) == TEST_OLD);

	go_folder(app, test_fast);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/* The same item dropped again while its folder is silent: whatever order the two take, the item replaced can be brought back. */
static void
test_drop_again(
	struct fm_app *app)
{
	char source[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	int recorded;
	int turn;
	int round;

	snprintf(source, sizeof(source), "%s/again", gate_slow);
	snprintf(here, sizeof(here), "%s/again-here", test_fast);
	snprintf(made, sizeof(made), "%s/again-here/again", test_fast);
	make_folder(here);
	gate_open();
	make_lines(source, TEST_BIG);
	make_lines(made, TEST_OLD);
	mount_slow();
	go_folder(app, test_fast);
	settle(app);
	recorded = app->undo.undo_count;

	gate_close();
	drop_start(app, source, here);
	drop_start(app, source, here);
	gate_open();

	/* Every question that comes is answered with Replace. */
	for (turn = 0; turn < 1000 && (app->task_count > 0 || app->collision_task != NULL); turn++) {
		tick(app, 1U);
		if (app->dialog == FM_DIALOG_COLLISION)
			fm_action_collision(app, FM_COLLISION_REPLACE);
		usleep(2000U);
	}
	check("again: both end", app->task_count == 0 && app->collision_task == NULL);
	check("again: the item arrives, and the source stays", file_size(made) == TEST_BIG && file_size(source) == TEST_BIG);

	/* Undone as far as it goes, the item first replaced is back. */
	for (round = 0; round < 2 && app->undo.undo_count > recorded; round++) {
		fm_action_undo(app, 0);
		drop_finish(app);
	}
	check("again: undone, the replaced item is back", file_size(made) == TEST_OLD);

	go_folder(app, test_fast);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/* A name taken after the look, while the operation waits its turn: both are kept. */
static void
test_taken_late(
	struct fm_app *app)
{
	char big[FM_PATH_MAX];
	char late[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	char kept[FM_PATH_MAX];
	int turn;

	snprintf(big, sizeof(big), "%s/late-big", gate_slow);
	snprintf(late, sizeof(late), "%s/late-one", gate_slow);
	snprintf(here, sizeof(here), "%s/late-here", test_fast);
	snprintf(made, sizeof(made), "%s/late-here/late-one", test_fast);
	snprintf(kept, sizeof(kept), "%s/late-here/late-one 2", test_fast);
	make_folder(here);
	gate_open();
	make_lines(big, TEST_BIG);
	make_lines(late, TEST_BIG);
	mount_slow();
	go_folder(app, test_fast);
	settle(app);

	/* The first copy stands at a read; the second is looked at and waits behind it. */
	read_hold(1);
	drop_start(app, big, here);
	tick(app, 1U);
	read_wait_held();
	drop_start(app, late, here);
	for (turn = 0; turn < 500 && app->collision_task != NULL; turn++) {
		tick(app, 1U);
		usleep(2000U);
	}
	check("late: looked at and waiting", app->collision_task == NULL && app->task_count == 2 && app->dialog == FM_DIALOG_NONE);
	make_lines(made, TEST_OLD);
	read_let_go(0);
	drop_finish(app);
	check("late: the item that came meanwhile is left alone", file_size(made) == TEST_OLD);
	check("late: the source arrives under another name", file_size(kept) == TEST_BIG);

	go_folder(app, test_fast);
	settle(app);
	fm_mounts_set(NULL, 0U);
}

/* Closing the window while it asks about a name, and while the folder an answer merges is read: nothing is moved. */
static void
test_release_asking(
	struct kl_text *text)
{
	static struct fm_app app;
	char source[FM_PATH_MAX];
	char inner[FM_PATH_MAX];
	char here[FM_PATH_MAX];
	char folder[FM_PATH_MAX];
	char made[FM_PATH_MAX];
	pthread_t opener;
	int came;

	snprintf(source, sizeof(source), "%s/asking-dir", gate_slow);
	snprintf(inner, sizeof(inner), "%s/asking-dir/inner", gate_slow);
	snprintf(here, sizeof(here), "%s/asking-here", test_fast);
	snprintf(folder, sizeof(folder), "%s/asking-here/asking-dir", test_fast);
	snprintf(made, sizeof(made), "%s/asking-here/asking-dir/inner", test_fast);
	make_folder(here);
	make_folder(folder);
	gate_open();
	make_folder(source);
	make_lines(inner, TEST_BIG);
	make_lines(made, TEST_OLD);
	mount_slow();

	/* While the card asks. */
	start_app(&app, text, test_fast);
	settle(&app);
	drop_start(&app, source, here);
	came = wait_question(&app);
	check("close asking: the folder is asked about", came);
	gate_reset_calls();
	fm_app_release(&app);
	check("close asking: the old item stays", file_size(made) == TEST_OLD);
	check("close asking: the source stays", file_size(inner) == TEST_BIG);
	check("close asking: the window's thread makes no call on the folder", gate_window_calls == 0U);

	/* While the folder is read for the merge. */
	start_app(&app, text, test_fast);
	settle(&app);
	drop_start(&app, source, here);
	came = wait_question(&app);
	check("close merging: the folder is asked about", came);
	gate_close();
	fm_action_collision(&app, FM_COLLISION_MERGE);
	check("close merging: the folder is being read", app.collision_look != NULL);
	gate_reset_calls();
	pthread_create(&opener, NULL, gate_open_soon, NULL);
	fm_app_release(&app);
	pthread_join(opener, NULL);
	check("close merging: the old item stays", file_size(made) == TEST_OLD);
	check("close merging: the source stays", file_size(inner) == TEST_BIG);
	check("close merging: the window's thread makes no call on the folder", gate_window_calls == 0U);
	fm_mounts_set(NULL, 0U);
}

/* What has no trash to undo into is noted once, as the task ends, and not again. */
static void
test_noted_once(void)
{
	struct fm_task *task;
	unsigned char *noted;
	char source[FM_PATH_MAX];
	char folder[FM_PATH_MAX];
	char *paths[1];

	snprintf(source, sizeof(source), "%s/once", test_fast);
	snprintf(folder, sizeof(folder), "%s/once-in", test_fast);
	make_folder(folder);
	make_file(source);
	paths[0] = source;
	task = fm_task_new(FM_TASK_COPY, paths, 1U, folder);
	if (task == NULL)
		exit(2);
	while (fm_task_step(task, 50U) != 0)
		continue;
	noted = task->trashless;
	check("noted: a copy that ended tells which results have no trash", noted != NULL && noted[0] == 0U);
	fm_task_cancel(task);
	(void)fm_task_step(task, 50U);
	check("noted: noted once", task->trashless == noted);
	fm_task_free(task);
}

/* Starts an app on a path, as files PATH does. */
static void
start_app(
	struct fm_app *app,
	struct kl_text *text,
	const char *start)
{
	int error;

	error = fm_app_init(app, text, start);
	if (error != 0)
		exit(2);
}

/* A window started on a file opens its folder with the file selected, and one on a server comes up at once. */
static void
test_start_paths(
	struct kl_text *text)
{
	static struct fm_app app;
	struct fm_location location;
	struct fm_tab *tab;
	char path[FM_PATH_MAX];
	int index;
	int recorded;

	/* A file on this computer. */
	gate_open();
	fm_mounts_set(NULL, 0U);
	snprintf(path, sizeof(path), "%s/a.txt", test_fast);
	start_app(&app, text, path);
	settle(&app);
	tab = fm_ui_tab(&app);
	check("start: a file opens its folder", strcmp(tab->history[tab->history_index].location.path, test_fast) == 0 && tab->listed);
	check("start: the file is selected", name_selected(&app, "a.txt") && tab->cursor == find_item(&app, "a.txt"));
	fm_app_release(&app);

	/* A path that is not there. */
	snprintf(path, sizeof(path), "%s/nothing", test_fast);
	start_app(&app, text, path);
	settle(&app);
	tab = fm_ui_tab(&app);
	draw_window(&app);
	check("start: a missing path says so", strcmp(tab->history[tab->history_index].location.path, path) == 0 && drawn_has("This folder can't be opened."));
	fm_app_release(&app);

	/* A file on a silent server. */
	mount_slow();
	gate_close();
	gate_reset_calls();
	snprintf(path, sizeof(path), "%s/item-03.txt", gate_slow);
	start_app(&app, text, path);
	check("start: a server's file does not hold the window", !gate_window_waits);
	check("start: the window asks nothing of it", gate_window_calls == 0U);
	gate_open();
	settle(&app);
	tab = fm_ui_tab(&app);
	check("start: its folder is listed", strcmp(tab->history[tab->history_index].location.path, gate_slow) == 0 && tab->listed);
	check("start: the server's file is selected", name_selected(&app, "item-03.txt"));

	/* The folder, not the file, is kept among the recent folders. */
	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_TODAY;
	snprintf(location.path, sizeof(location.path), "%s", app.home);
	fm_ui_go(&app, &location);
	recorded = 0;
	for (index = 0; index < app.dashboard.folder_count; index++) {
		if (strcmp(app.dashboard.folders[index], path) == 0)
			recorded = 2;
		else if (recorded == 0 && strcmp(app.dashboard.folders[index], gate_slow) == 0)
			recorded = 1;
	}
	check("start: the folder is recent, the file is not", recorded == 1);
	fm_app_release(&app);
	fm_mounts_set(NULL, 0U);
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
	if (test_drawn_count < TEST_DRAWN) {
		snprintf(test_drawn[test_drawn_count], TEST_TEXT, "%.*s", (int)length, string);
		test_drawn_count++;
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
	if (test_drawn_count < TEST_DRAWN) {
		snprintf(test_drawn[test_drawn_count], TEST_TEXT, "%s", string);
		test_drawn_count++;
	}

	return __real_kl_text_draw_fit(text, canvas, x, baseline, string, pixels, bold, width, color);
}

/* The folder calls pass the gate. */
DIR *
__wrap_opendir(
	const char *path)
{
	gate_pass(path, 1);
	if (test_open_error != 0 && strcmp(path, gate_slow) == 0) {
		errno = test_open_error;
		return NULL;
	}
	return __real_opendir(path);
}

int
__wrap_stat(
	const char *path,
	struct stat *status)
{
	size_t length;
	int error;

	gate_pass(path, 0);
	length = strlen(gate_slow);
	if (test_stat_fails && length != 0U && strncmp(path, gate_slow, length) == 0) {
		errno = EIO;
		return -1;
	}
	error = __real_stat(path, status);
	if (error == 0 && test_far[0] != '\0' && strcmp(path, test_far) == 0)
		status->st_dev += 1U;
	return error;
}

int
__wrap_open(
	const char *path,
	int flags,
	...)
{
	va_list arguments;
	mode_t mode;
	size_t length;
	int descriptor;

	gate_pass(path, 3);
	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = (mode_t)va_arg(arguments, int);
		va_end(arguments);
	}
	descriptor = __real_open(path, flags, mode);

	/* The file of the slow folder a job reads is the one whose reads can be held. */
	length = strlen(gate_slow);
	if (descriptor >= 0 &&
	    (flags & O_ACCMODE) == O_RDONLY &&
	    length != 0U &&
	    strncmp(path, gate_slow, length) == 0 &&
	    !pthread_equal(pthread_self(), gate_window_thread)) {
		pthread_mutex_lock(&gate_lock);
		gate_read_fd = descriptor;
		pthread_mutex_unlock(&gate_lock);
	}
	return descriptor;
}

ssize_t
__wrap_read(
	int descriptor,
	void *buffer,
	size_t size)
{
	int failed;

	failed = 0;
	pthread_mutex_lock(&gate_lock);
	if (descriptor == gate_read_fd && gate_reads_let >= 0) {
		if (gate_reads_let == 0) {
			gate_read_held = 1;
			pthread_cond_broadcast(&gate_change);
			while (gate_reads_let == 0)
				pthread_cond_wait(&gate_change, &gate_lock);
			gate_read_held = 0;
			failed = gate_read_fail;
		} else {
			gate_reads_let--;
		}
	}
	pthread_mutex_unlock(&gate_lock);

	if (failed) {
		errno = EIO;
		return -1;
	}
	return __real_read(descriptor, buffer, size);
}

int
__wrap_lstat(
	const char *path,
	struct stat *status)
{
	gate_pass(path, 2);
	return __real_lstat(path, status);
}

/* Host stand-ins for the desktop, the settings store and the preview service. */
unsigned kl_appearance_get(const struct kl_appearance *a) { UNUSED_PARAMETER(a); return KL_APPEARANCE_LIGHT; }
struct kl_settings *kl_settings_open(struct wl_display *d, const char *a) { UNUSED_PARAMETER(d); UNUSED_PARAMETER(a); return NULL; }
void kl_settings_close(struct kl_settings *s) { UNUSED_PARAMETER(s); }
int kl_settings_get(const struct kl_settings *s, const char *k, char *v, size_t n, unsigned *f) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(v); UNUSED_PARAMETER(n); UNUSED_PARAMETER(f); return ENOENT; }
int kl_settings_get_int(const struct kl_settings *s, const char *k, int f) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); return f; }
int kl_settings_set(struct kl_settings *s, const char *k, const char *v, uint32_t *r) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(v); UNUSED_PARAMETER(r); return 0; }
int kl_settings_set_int(struct kl_settings *s, const char *k, int v, uint32_t *r) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(v); UNUSED_PARAMETER(r); return 0; }
int kl_settings_reset(struct kl_settings *s, const char *k, uint32_t *r) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(r); return 0; }
int kl_recent_add(const char *p, const char *a) { UNUSED_PARAMETER(a); snprintf(test_opened, sizeof(test_opened), "%s", p); return 0; }
int kl_recent_clear(void) { return 0; }
int kl_recent_keep(int *k) { if (k != NULL) *k = 1; return 0; }
int kl_recent_list(struct kl_recent_item *items, size_t capacity, size_t *count)
{
	*count = 0U;
	if (test_recent[0] == '\0' || capacity == 0U)
		return 0;
	memset(&items[0], 0, sizeof(items[0]));
	snprintf(items[0].path, sizeof(items[0].path), "%s", test_recent);
	items[0].time = 1000000000;
	*count = 1U;
	return 0;
}
int kl_launch(struct kl_app *a, const struct kl_launch_options *o)
{
	UNUSED_PARAMETER(a);
	UNUSED_PARAMETER(o);
	return 0;
}
int kl_process_start(struct kl_app *a, const struct kl_process_options *o, struct kl_process **p) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(o); UNUSED_PARAMETER(p); return ENOENT; }
void kl_process_close(struct kl_process *p) { UNUSED_PARAMETER(p); }
unsigned kl_process_exit(const struct kl_process *p, int *c) { UNUSED_PARAMETER(p); if (c != NULL) *c = 0; return 0U; }
int kl_process_kill(struct kl_process *p, unsigned h) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(h); return 0; }
int kl_process_read_line(struct kl_process *p, unsigned s, char *l, size_t n) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(s); UNUSED_PARAMETER(l); UNUSED_PARAMETER(n); return 0; }
/* A child of an opened file: it leaves a thumbnail at once, or (a file named bad) says it is damaged. */
int preview_start_open(int input, const char *output, const struct preview_request *r, uint64_t limit_ms, struct preview_job *j)
{
	static const unsigned char pixels[4 * 4 * 3];
	char link[64];
	char path[FM_PATH_MAX];
	ssize_t length;
	FILE *file;

	snprintf(link, sizeof(link), "/proc/self/fd/%d", input);
	length = readlink(link, path, sizeof(path) - 1U);
	(void)close(input);
	if (length < 0)
		return errno;
	path[length] = '\0';
	test_made++;
	if (limit_ms == 0U)
		test_made_untimed++;
	memset(j, 0, sizeof(*j));
	j->finished = 1;
	if (strstr(path, "bad") != NULL) {
		j->status = PREVIEW_DAMAGED;
		return 0;
	}
	file = fopen(output, "wb");
	if (file == NULL)
		return errno;
	fprintf(file, "P6\n# %s\n4 4\n255\n", r->stamp);
	(void)fwrite(pixels, 1U, sizeof(pixels), file);
	fclose(file);
	return 0;
}
uint64_t preview_limit_ms(int input) { UNUSED_PARAMETER(input); return PREVIEW_LIMIT_MS; }
int preview_poll(struct preview_job *j) { return j->finished; }
int preview_picture(const char *i, const struct preview_request *r, struct preview_picture *p) { UNUSED_PARAMETER(i); UNUSED_PARAMETER(r); UNUSED_PARAMETER(p); return ENOENT; }
int preview_picture_begin(const char *i, const struct preview_request *r, struct preview_pending *p) { UNUSED_PARAMETER(i); UNUSED_PARAMETER(r); UNUSED_PARAMETER(p); return ENOENT; }
int preview_picture_follow(struct preview_pending *p, struct preview_picture *pic, int *e) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(pic); if (e != NULL) *e = 0; return 0; }
void preview_picture_cancel(struct preview_pending *p) { UNUSED_PARAMETER(p); }
int preview_status_error(int s) { return s == PREVIEW_OK ? 0 : EINVAL; }

/* Forgets the calls the window made so far. */
static void
gate_reset_calls(void)
{
	pthread_mutex_lock(&gate_lock);
	gate_window_calls = 0U;
	gate_window_waits = 0;
	pthread_mutex_unlock(&gate_lock);
}

/* Reports how many times the slow folder itself was opened. */
static unsigned
gate_count_opens(void)
{
	unsigned opens;

	pthread_mutex_lock(&gate_lock);
	opens = gate_opens;
	pthread_mutex_unlock(&gate_lock);
	return opens;
}

/* Waits until a reading stands at the gate, at most a few seconds. */
static void
gate_wait_blocked(void)
{
	struct timespec until;
	int error;

	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += 5;
	pthread_mutex_lock(&gate_lock);
	error = 0;
	while (gate_blocked == 0U && error == 0)
		error = pthread_cond_timedwait(&gate_change, &gate_lock, &until);
	pthread_mutex_unlock(&gate_lock);
	check("a reading reached the folder", error == 0);
}

/* Goes to a folder in the tab shown. */
static void
go_folder(
	struct fm_app *app,
	const char *path)
{
	struct fm_location location;

	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_FOLDER;
	snprintf(location.path, sizeof(location.path), "%s", path);
	fm_ui_go(app, &location);
}

/* Lets time pass for the app. */
static void
tick(
	struct fm_app *app,
	uint64_t step)
{
	test_now += step;
	fm_ui_tick(app, test_now);
}

/* Ticks until the shown tab's readings and checks are done and taken. */
static void
settle(
	struct fm_app *app)
{
	struct fm_tab *tab;
	int round;

	tick(app, 1U);
	for (round = 0; round < 40; round++) {
		tab = fm_ui_tab(app);
		if (tab->reading == NULL && tab->check == NULL)
			return;
		if (tab->reading != NULL) {
			(void)fm_work_wait(tab->reading, 200U);
		} else {
			(void)fm_work_wait(tab->check, 200U);
		}
		tick(app, 1U);
	}
	check("the reading finished", 0);
}

/* Finds an item of the shown listing by its name: its index, or -1. */
static int
find_item(
	struct fm_app *app,
	const char *name)
{
	struct fm_tab *tab;

	tab = fm_ui_tab(app);
	return fm_select_find(tab, name);
}

/* Tells whether an item of the shown listing is selected. */
static int
name_selected(
	struct fm_app *app,
	const char *name)
{
	int index;

	index = find_item(app, name);
	if (index < 0)
		return 0;
	return fm_ui_tab(app)->listing.entries[index].selected;
}

/* A folder that answers soon is listed at once; a slow one stays empty until it answers. */
static void
test_read_folder(
	struct fm_app *app)
{
	struct fm_tab *tab;

	gate_open();
	go_folder(app, test_fast);
	tab = fm_ui_tab(app);
	check("fast: listed at once", tab->reading == NULL && tab->listed && tab->listing.count == 2U);

	gate_close();
	gate_reset_calls();
	go_folder(app, gate_slow);
	tab = fm_ui_tab(app);
	check("slow: nothing listed yet", tab->reading != NULL && !tab->listed && tab->listing.count == 0U && tab->slow);
	tick(app, 1U);
	check("slow: still reading after a tick", tab->reading != NULL && !tab->listed);
	check("slow: the window made no call on the folder", gate_window_calls == 0U);
	gate_open();
	settle(app);
	check("slow: listed once it answers", tab->listed && tab->listing.count == 12U && tab->listing.error == 0);

	/* A reading begun by an event after the loop's time, taken at once by the tick at that time, is a quick one. */
	tab->slow = 1;
	app->now = test_now + 500U;
	fm_ui_reload(app, tab);
	check("slow: a folder found slow is not waited for", tab->reading != NULL);
	if (tab->reading != NULL)
		(void)fm_work_wait(tab->reading, 5000U);
	tick(app, 1U);
	check("slow: answering quickly, it is waited for again", tab->reading == NULL && !tab->slow);
	test_now += 500U;
}

/* Going back while a folder is read drops the reading, and what a place was left with stays. */
static void
test_back_drops(
	struct fm_app *app)
{
	struct fm_tab *tab;

	gate_open();
	go_folder(app, test_fast);
	go_folder(app, gate_slow);
	settle(app);
	tab = fm_ui_tab(app);
	fm_select_only(tab, find_item(app, "item-03.txt"));
	tab->scroll = 7;
	go_folder(app, test_fast);

	/* Back to the slow folder, silent: nothing listed; back again before it answers. */
	gate_close();
	gate_reset_calls();
	fm_ui_back(app);
	check("back: returns without the folder", tab->reading != NULL && !tab->listed);
	fm_ui_back(app);
	check("back again: the place before is shown at once", tab->listed && tab->reading == NULL);
	check("back: the window made no call on the folder", gate_window_calls == 0U);
	gate_open();
	usleep(100000U);
	tick(app, 1U);
	check("back: the late result is not put in", tab->listing.count != 12U);

	/* Forward again: the scroll and the cursor it was left with are back. */
	gate_close();
	fm_ui_forward(app);
	check("forward: nothing listed yet", tab->reading != NULL && !tab->listed);
	gate_open();
	settle(app);
	check("forward: the scroll is back", tab->scroll == 7);
	check("forward: the cursor is back", tab->cursor >= 0 && tab->cursor == find_item(app, "item-03.txt"));
}

/* A reading goes on while another tab is shown, and a tab closes while it reads. */
static void
test_tabs(
	struct fm_app *app)
{
	struct fm_tab *tab;
	struct fm_location location;
	unsigned opens;

	gate_open();
	go_folder(app, test_fast);
	gate_close();
	go_folder(app, gate_slow);
	gate_wait_blocked();
	opens = gate_count_opens();

	/* A second tab, and back: the reading is not begun again. */
	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_FOLDER;
	snprintf(location.path, sizeof(location.path), "%s", test_fast);
	fm_tabs_new(app, &location);
	fm_tabs_select(app, 0);
	tab = fm_ui_tab(app);
	check("tabs: the reading goes on", tab->reading != NULL);
	check("tabs: it is not begun again", gate_count_opens() == opens);
	gate_open();
	settle(app);
	check("tabs: listed once it answers", tab->listed && tab->listing.count == 12U);

	/* The second tab reads the slow folder and is closed. */
	fm_tabs_select(app, 1);
	gate_close();
	go_folder(app, gate_slow);
	gate_wait_blocked();
	fm_tabs_close(app, 1);
	check("tabs: closed while reading", app->tab_count == 1);
	gate_open();
	usleep(100000U);
	tick(app, 1U);
}

/* A listed folder read again keeps its items and the selection made meanwhile; asked twice, it is read once more. */
static void
test_reload(
	struct fm_app *app)
{
	struct fm_tab *tab;
	char path[FM_PATH_MAX];
	unsigned opens;

	gate_open();
	go_folder(app, gate_slow);
	settle(app);
	tab = fm_ui_tab(app);

	gate_close();
	fm_ui_reload(app, tab);
	check("reload: the old items stay", tab->reading != NULL && tab->listed && tab->listing.count == 12U);
	fm_select_only(tab, find_item(app, "item-05.txt"));
	snprintf(path, sizeof(path), "%s/item-12.txt", gate_slow);
	make_file(path);
	gate_open();
	settle(app);
	check("reload: the new item is listed", tab->listing.count == 13U);
	check("reload: the selection made meanwhile is kept", name_selected(app, "item-05.txt"));
	(void)unlink(path);

	/* Asked for again while it reads: one more reading, and no more. */
	gate_close();
	opens = gate_count_opens();
	fm_ui_reload(app, tab);
	gate_wait_blocked();
	fm_ui_reload(app, tab);
	fm_ui_reload(app, tab);
	gate_open();
	settle(app);
	check("reload twice: read once more", gate_count_opens() == opens + 2U);
	check("reload twice: the last reading is shown", tab->listing.count == 12U);
}

/* Paths to select wait for the last reading, and are dropped when the tab goes elsewhere. */
static void
test_select_paths(
	struct fm_app *app)
{
	struct fm_tab *tab;
	char path[FM_PATH_MAX];

	gate_open();
	go_folder(app, gate_slow);
	settle(app);
	tab = fm_ui_tab(app);

	/* An operation's outcome, asked for while a reading is under way. */
	gate_close();
	fm_ui_reload(app, tab);
	gate_wait_blocked();
	fm_select_none(tab);
	snprintf(path, sizeof(path), "%s/item-07.txt", gate_slow);
	app->select_paths = calloc(1U, sizeof(app->select_paths[0]));
	app->select_paths[0] = strdup(path);
	app->select_count = 1U;
	fm_ui_reload(app, tab);
	gate_open();
	settle(app);
	check("select: the made item is selected after the last reading", name_selected(app, "item-07.txt"));
	check("select: the cursor is on it", tab->cursor == find_item(app, "item-07.txt"));
	check("select: the paths are used", app->select_count == 0U);

	/* Waiting paths go when the tab goes elsewhere. */
	app->select_paths = calloc(1U, sizeof(app->select_paths[0]));
	app->select_paths[0] = strdup(path);
	app->select_count = 1U;
	go_folder(app, test_fast);
	check("select: dropped on leaving", app->select_count == 0U);
}
