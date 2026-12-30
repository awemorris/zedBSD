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
 * call itself.
 *
 *   test FONT FALLBACK WORKDIR
 */

#include "files.h"
#include "userland/desktop/preview/client.h"

#include <keiland/keiland.h>

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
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
 * how many calls the window's own thread made under it.  The lock protects
 * all of them; slow is set once before the calls are held.
 */
static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_change = PTHREAD_COND_INITIALIZER;
static int gate_closed;
static int gate_window_waits;
static unsigned gate_blocked;
static unsigned gate_opens;
static unsigned gate_window_calls;
static char gate_slow[FM_PATH_MAX];
static pthread_t gate_window_thread;

/* The words the last frame drew. */
static char test_drawn[TEST_DRAWN][TEST_TEXT];
static unsigned test_drawn_count;

/* The paths the desktop was asked to launch. */
static char test_launched[FM_PATH_MAX];

/* The recent file the Today page lists, when set. */
static char test_recent[FM_PATH_MAX];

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

static void check(const char *name, int condition);
static void gate_pass(const char *path, int open);
static void gate_close(void);
static void gate_open(void);
static void *gate_open_later(void *argument);
static void setup_home(const char *home);
static void make_folder(const char *path);
static void make_file(const char *path);
static void test_go_returns(struct fm_app *app);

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

	/* The fonts and a work folder. */
	if (argc < 4) {
		fprintf(stderr, "usage: %s FONT FALLBACK WORKDIR\n", argv[0]);
		return 2;
	}
	gate_window_thread = pthread_self();

	/* The home, and the folder whose calls are held. */
	snprintf(home, sizeof(home), "%s/home", argv[3]);
	setup_home(home);
	snprintf(gate_slow, sizeof(gate_slow), "%s/slow", argv[3]);
	make_folder(gate_slow);
	for (index = 0; index < 12; index++) {
		snprintf(path, sizeof(path), "%s/item-%02d.txt", gate_slow, index);
		make_file(path);
	}

	/* The fonts and the palette the drawing uses. */
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "files-async: fonts\n");
		return 2;
	}
	fm_palette_set();

	/* The app at the home. */
	error = fm_app_init(&app, &text, home);
	if (error != 0)
		return 2;

	/* The scenes. */
	test_go_returns(&app);

	/* The app and the fonts go; the threads of any reading finish. */
	gate_open();
	fm_app_release(&app);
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

/* Lets a call on the slow folder wait while the gate is closed, and counts the window's own. */
static void
gate_pass(
	const char *path,
	int open)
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
	if (open && path[length] == '\0')
		gate_opens++;

	/* Waits until the gate opens; the window itself gives up after a while, so that a wrong wait fails and does not hang. */
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += 3;
	while (gate_closed) {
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
	pthread_cond_broadcast(&gate_change);
	pthread_mutex_unlock(&gate_lock);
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
	pthread_mutex_unlock(&gate_lock);
	check("go: returns while the folder is silent", !waits && gate_closed);
	check("go: the window's thread makes no call on the folder", gate_window_calls == 0U);
	pthread_join(opener, NULL);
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
	return __real_opendir(path);
}

int
__wrap_stat(
	const char *path,
	struct stat *status)
{
	gate_pass(path, 0);
	return __real_stat(path, status);
}

int
__wrap_lstat(
	const char *path,
	struct stat *status)
{
	gate_pass(path, 0);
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
int kl_recent_add(const char *p, const char *a) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(a); return 0; }
int kl_recent_clear(void) { return 0; }
int kl_recent_keep(int *k) { if (k != NULL) *k = 1; return 0; }
int kl_recent_list(struct kl_recent_item *items, size_t capacity, size_t *count)
{
	*count = 0U;
	if (test_recent[0] == '\0' || capacity == 0U)
		return 0;
	memset(&items[0], 0, sizeof(items[0]));
	snprintf(items[0].path, sizeof(items[0].path), "%s", test_recent);
	*count = 1U;
	return 0;
}
int kl_launch(struct kl_app *a, const struct kl_launch_options *o)
{
	UNUSED_PARAMETER(a);
	if (o != NULL && o->argv != NULL && o->argv[0] != NULL && o->argv[1] != NULL)
		snprintf(test_launched, sizeof(test_launched), "%s", o->argv[1]);
	return 0;
}
int kl_process_start(struct kl_app *a, const struct kl_process_options *o, struct kl_process **p) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(o); UNUSED_PARAMETER(p); return ENOENT; }
void kl_process_close(struct kl_process *p) { UNUSED_PARAMETER(p); }
unsigned kl_process_exit(const struct kl_process *p, int *c) { UNUSED_PARAMETER(p); if (c != NULL) *c = 0; return 0U; }
int kl_process_kill(struct kl_process *p, unsigned h) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(h); return 0; }
int kl_process_read_line(struct kl_process *p, unsigned s, char *l, size_t n) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(s); UNUSED_PARAMETER(l); UNUSED_PARAMETER(n); return 0; }
int preview_start(const char *i, const char *o, const struct preview_request *r, struct preview_job *j) { UNUSED_PARAMETER(i); UNUSED_PARAMETER(o); UNUSED_PARAMETER(r); UNUSED_PARAMETER(j); return ENOENT; }
int preview_poll(struct preview_job *j) { UNUSED_PARAMETER(j); return 0; }
int preview_picture(const char *i, const struct preview_request *r, struct preview_picture *p) { UNUSED_PARAMETER(i); UNUSED_PARAMETER(r); UNUSED_PARAMETER(p); return ENOENT; }
int preview_picture_begin(const char *i, const struct preview_request *r, struct preview_pending *p) { UNUSED_PARAMETER(i); UNUSED_PARAMETER(r); UNUSED_PARAMETER(p); return ENOENT; }
int preview_picture_follow(struct preview_pending *p, struct preview_picture *pic, int *e) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(pic); if (e != NULL) *e = 0; return 0; }
void preview_picture_cancel(struct preview_pending *p) { UNUSED_PARAMETER(p); }
int preview_status_error(int s) { UNUSED_PARAMETER(s); return EIO; }
