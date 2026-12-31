/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Files' Servers group: the sidebar rows of the registrations
 * Remote Files' daemon tells, their marks, the mounted servers in the table of
 * mounts, and that no file system under a server's mount is asked about.
 *
 *   files-servers-test FONT FALLBACK WORKDIR [SHOTDIR]
 *
 * With SHOTDIR the frames of a window without registrations and with two are
 * written there as PPM files.
 */

#include "files.h"
#include "mounts.h"
#include "ops.h"
#include "userland/desktop/libkeiland/settings-private.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/preview/client.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

/* Suppresses unused parameter warnings in host stubs. */
#define UNUSED_PARAMETER(name) ((void)(name))

/* The control opcode of MOUNTS, as Remote Files' daemon has it. */
#define TEST_OP_MOUNTS		258U

/* The window's frame. */
#define TEST_WIDTH		1120
#define TEST_HEIGHT		720

/* The room of the fake daemon's answers. */
#define TEST_JSON_ROOM		32768

/* A host settings stub instance. */
struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
	uint32_t next_request;
};

/* The fake remotefilesd, served on a thread of its own. */
struct fake_server {
	pthread_mutex_t lock;
	pthread_t thread;
	int started;
	int stop;
	struct ol_control_server *server;
	char mounts_json[TEST_JSON_ROOM];
	char status_json[4096];
	int status_pending;
	int mounts_error;
	unsigned mounts_calls;
};

/* How many checks ran and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The window under test, and the canvas it draws on. */
static struct fm_app test_app;
static struct kl_canvas test_canvas;
static uint32_t *test_pixels;

/* The fake daemon. */
static struct fake_server test_server;

/* The folder whose file system calls are counted, and how many there were. */
static pthread_mutex_t watch_lock = PTHREAD_MUTEX_INITIALIZER;
static char watch_prefix[FM_PATH_MAX];
static unsigned watch_count;

/* Link-time --wrap targets of the C library. */
int __real_stat(const char *path, struct stat *status);
int __real_lstat(const char *path, struct stat *status);
int __real_statvfs(const char *path, struct statvfs *status);
int __real_open(const char *path, int flags, ...);
DIR *__real_opendir(const char *path);
int __wrap_stat(const char *path, struct stat *status);
int __wrap_lstat(const char *path, struct stat *status);
int __wrap_statvfs(const char *path, struct statvfs *status);
int __wrap_open(const char *path, int flags, ...);
DIR *__wrap_opendir(const char *path);

static void check(const char *name, int cond);
static int64_t test_now_ms(void);
static void sleep_ms(unsigned ms);
static void watch_reset(const char *prefix);
static unsigned watch_get(void);
static void watch_record(const char *path);
static int mkdir_p(const char *path);
static void *server_thread(void *arg);
static int server_start(const char *home_dir, const char *mounts_json);
static void server_stop(void);
static void server_mounts(const char *mounts_json, int error);
static void server_status(const char *accounts);
static unsigned server_calls(void);
static void pump(unsigned max_ms);
static int send_and_wait(const char *accounts);
static void draw_frame(void);
static void write_shot(const char *directory, const char *name);
static int find_place(const char *label);
static int find_server_place(const char *label);
static unsigned count_server_places(void);
static int find_hit(unsigned kind, int index, struct kl_rect *rect);
static void set_desktop_mount(const char *path, const char *type);
static void wait_server_places(unsigned count);
static void set_home(const char *home);
static void test_server_table(const char *work_dir);
static void test_no_registration(struct kl_text *text, const char *work_dir, const char *shots);
static void test_group_and_marks(struct kl_text *text, const char *work_dir, const char *shots);
static void test_nothing_is_asked(struct kl_text *text, const char *work_dir);
static void test_bad_answers(struct kl_text *text, const char *work_dir);

/* Counts a stat under the watched folder. */
int
__wrap_stat(
	const char *path,
	struct stat *status)
{
	watch_record(path);
	return __real_stat(path, status);
}

/* Counts an lstat under the watched folder. */
int
__wrap_lstat(
	const char *path,
	struct stat *status)
{
	watch_record(path);
	return __real_lstat(path, status);
}

/* Counts a statvfs under the watched folder. */
int
__wrap_statvfs(
	const char *path,
	struct statvfs *status)
{
	watch_record(path);
	return __real_statvfs(path, status);
}

/* Counts an open under the watched folder. */
int
__wrap_open(
	const char *path,
	int flags,
	...)
{
	mode_t mode;
	va_list ap;

	watch_record(path);

	/* The mode comes only with O_CREAT. */
	if ((flags & O_CREAT) != 0) {
		va_start(ap, flags);
		mode = (mode_t)va_arg(ap, int);
		va_end(ap);
		return __real_open(path, flags, mode);
	}

	return __real_open(path, flags);
}

/* Counts an opendir under the watched folder. */
DIR *
__wrap_opendir(
	const char *path)
{
	watch_record(path);
	return __real_opendir(path);
}

/* Records one check. */
static void
check(
	const char *name,
	int cond)
{
	test_checks++;
	if (cond == 0) {
		test_failures++;
		fprintf(stderr, "FAIL: %s\n", name);
	}
}

/* Monotonic milliseconds. */
static int64_t
test_now_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

/* Sleeps for a while. */
static void
sleep_ms(
	unsigned ms)
{
	struct timespec req;

	req.tv_sec = (time_t)(ms / 1000U);
	req.tv_nsec = (long)(ms % 1000U) * 1000000L;
	(void)nanosleep(&req, NULL);
}

/* Counts anew the calls under a folder. */
static void
watch_reset(
	const char *prefix)
{
	(void)pthread_mutex_lock(&watch_lock);
	snprintf(watch_prefix, sizeof(watch_prefix), "%s", prefix);
	watch_count = 0U;
	(void)pthread_mutex_unlock(&watch_lock);
}

/* How many calls under the watched folder there were. */
static unsigned
watch_get(void)
{
	unsigned count;

	(void)pthread_mutex_lock(&watch_lock);
	count = watch_count;
	(void)pthread_mutex_unlock(&watch_lock);
	return count;
}

/* Counts a call whose path is the watched folder or lies below it. */
static void
watch_record(
	const char *path)
{
	size_t len;

	if (path == NULL)
		return;
	(void)pthread_mutex_lock(&watch_lock);
	len = strlen(watch_prefix);
	if (len > 0U && strncmp(path, watch_prefix, len) == 0 && (path[len] == '/' || path[len] == '\0'))
		watch_count++;
	(void)pthread_mutex_unlock(&watch_lock);
}

/* Makes a folder and those above it. */
static int
mkdir_p(
	const char *path)
{
	char copy[FM_PATH_MAX];
	char *slash;

	snprintf(copy, sizeof(copy), "%s", path);
	for (slash = strchr(copy + 1, '/'); slash != NULL; slash = strchr(slash + 1, '/')) {
		*slash = '\0';
		if (mkdir(copy, 0755) != 0 && errno != EEXIST)
			return errno;
		*slash = '/';
	}
	if (mkdir(copy, 0755) != 0 && errno != EEXIST)
		return errno;
	return 0;
}

/* Serves the control socket until told to stop. */
static void *
server_thread(
	void *arg)
{
	struct pollfd fds[32];
	struct ol_control_request req;
	static char status_json[4096];
	static char mounts_json[TEST_JSON_ROOM];
	size_t nfds;
	int stop_now;
	int do_status;
	int mounts_error;
	int rc;

	UNUSED_PARAMETER(arg);

	for (;;) {
		(void)pthread_mutex_lock(&test_server.lock);
		stop_now = test_server.stop;
		snprintf(status_json, sizeof(status_json), "%s", test_server.status_json);
		do_status = test_server.status_pending;
		test_server.status_pending = 0;
		(void)pthread_mutex_unlock(&test_server.lock);
		if (stop_now != 0)
			break;
		if (do_status != 0)
			ol_control_server_notify_status(test_server.server);

		nfds = ol_control_server_fill_poll(test_server.server, fds, 32U);
		rc = poll(fds, (nfds_t)nfds, 20);
		if (rc < 0 && errno != EINTR)
			break;
		(void)ol_control_server_step(test_server.server, fds, nfds, test_now_ms(), status_json, strlen(status_json));

		while (ol_control_server_take(test_server.server, &req) != 0) {
			(void)pthread_mutex_lock(&test_server.lock);
			if (req.op == TEST_OP_MOUNTS) {
				test_server.mounts_calls++;
				mounts_error = test_server.mounts_error;
				snprintf(mounts_json, sizeof(mounts_json), "%s", test_server.mounts_json);
				if (mounts_error != 0)
					(void)ol_control_server_reply_error(test_server.server, req.client_id, req.request, mounts_error);
				else
					(void)ol_control_server_reply(test_server.server, req.client_id, OL_OP_RESULT, req.request,
								      mounts_json, strlen(mounts_json));
			} else {
				(void)ol_control_server_reply_error(test_server.server, req.client_id, req.request, 0);
			}
			(void)pthread_mutex_unlock(&test_server.lock);
			free(req.json);
		}

		(void)ol_control_server_flush_watches(test_server.server, test_now_ms(), status_json, strlen(status_json));
	}

	return NULL;
}

/* Starts the fake daemon under a home folder. */
static int
server_start(
	const char *home_dir,
	const char *mounts_json)
{
	char kind_dir[FM_PATH_MAX];
	char socket_path[FM_PATH_MAX];
	int error;

	(void)pthread_mutex_init(&test_server.lock, NULL);
	test_server.stop = 0;
	test_server.mounts_calls = 0U;
	test_server.mounts_error = 0;
	test_server.status_pending = 0;
	snprintf(test_server.status_json, sizeof(test_server.status_json), "{\"kind\":\"remote\",\"accounts\":[]}");
	snprintf(test_server.mounts_json, sizeof(test_server.mounts_json), "%s", mounts_json);

	snprintf(kind_dir, sizeof(kind_dir), "%s/.local/share/keiland/remote", home_dir);
	error = mkdir_p(kind_dir);
	if (error != 0)
		return error;
	snprintf(socket_path, sizeof(socket_path), "%s/control.sock", kind_dir);
	error = ol_control_server_open(socket_path, "remote", &test_server.server);
	if (error != 0)
		return error;
	error = pthread_create(&test_server.thread, NULL, server_thread, NULL);
	if (error != 0) {
		ol_control_server_close(test_server.server);
		return error;
	}
	test_server.started = 1;
	return 0;
}

/* Stops the fake daemon. */
static void
server_stop(void)
{
	if (test_server.started == 0)
		return;
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.stop = 1;
	(void)pthread_mutex_unlock(&test_server.lock);
	(void)pthread_join(test_server.thread, NULL);
	ol_control_server_close(test_server.server);
	test_server.server = NULL;
	test_server.started = 0;
	(void)pthread_mutex_destroy(&test_server.lock);
}

/* Changes what MOUNTS answers: a text, or an error reply. */
static void
server_mounts(
	const char *mounts_json,
	int error)
{
	(void)pthread_mutex_lock(&test_server.lock);
	if (mounts_json != NULL)
		snprintf(test_server.mounts_json, sizeof(test_server.mounts_json), "%s", mounts_json);
	test_server.mounts_error = error;
	(void)pthread_mutex_unlock(&test_server.lock);
}

/* Sends a status with the accounts given. */
static void
server_status(
	const char *accounts)
{
	(void)pthread_mutex_lock(&test_server.lock);
	snprintf(test_server.status_json, sizeof(test_server.status_json), "{\"kind\":\"remote\",\"accounts\":[%s]}", accounts);
	test_server.status_pending = 1;
	(void)pthread_mutex_unlock(&test_server.lock);
}

/* How many MOUNTS requests came. */
static unsigned
server_calls(void)
{
	unsigned calls;

	(void)pthread_mutex_lock(&test_server.lock);
	calls = test_server.mounts_calls;
	(void)pthread_mutex_unlock(&test_server.lock);
	return calls;
}

/* Runs the window's ticks for a while. */
static void
pump(
	unsigned max_ms)
{
	int64_t start;

	start = test_now_ms();
	for (;;) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (test_now_ms() - start >= (int64_t)max_ms)
			break;
		sleep_ms(10U);
	}
}

/* Sends a status and waits for the MOUNTS it brings and its answer; 0 when none came. */
static int
send_and_wait(
	const char *accounts)
{
	int64_t deadline;
	unsigned before;

	before = server_calls();
	server_status(accounts);
	deadline = test_now_ms() + 15000;
	while (test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (server_calls() > before)
			break;
		sleep_ms(10U);
	}
	pump(500U);
	return server_calls() > before;
}

/* Draws one whole frame. */
static void
draw_frame(void)
{
	memset(test_pixels, 0, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(uint32_t));
	test_app.dirty = 1;
	fm_ui_draw(&test_app, &test_canvas);
}

/* Writes the frame as a PPM file, when a folder for the pictures was given. */
static void
write_shot(
	const char *directory,
	const char *name)
{
	char path[FM_PATH_MAX];
	uint32_t pixel;
	size_t index;
	FILE *out;

	if (directory == NULL)
		return;
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	out = fopen(path, "wb");
	if (out == NULL) {
		check("shot_open", 0);
		return;
	}
	fprintf(out, "P6\n%d %d\n255\n", TEST_WIDTH, TEST_HEIGHT);
	for (index = 0U; index < (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT; index++) {
		pixel = test_pixels[index];
		fputc((int)((pixel >> 16) & 0xffU), out);
		fputc((int)((pixel >> 8) & 0xffU), out);
		fputc((int)(pixel & 0xffU), out);
	}
	fclose(out);
}

/* The first sidebar row with a label, or -1. */
static int
find_place(
	const char *label)
{
	int index;

	for (index = 0; index < test_app.places.count; index++) {
		if (strcmp(test_app.places.items[index].label, label) == 0)
			return index;
	}
	return -1;
}

/* The row of the Servers section with a label, or -1. */
static int
find_server_place(
	const char *label)
{
	int index;

	for (index = 0; index < test_app.places.count; index++) {
		if (test_app.places.items[index].section == FM_SECTION_SERVERS &&
		    strcmp(test_app.places.items[index].label, label) == 0)
			return index;
	}
	return -1;
}

/* How many rows the Servers section has. */
static unsigned
count_server_places(void)
{
	unsigned count;
	int index;

	count = 0U;
	for (index = 0; index < test_app.places.count; index++) {
		if (test_app.places.items[index].section == FM_SECTION_SERVERS)
			count++;
	}
	return count;
}

/* A hit of the last frame. */
static int
find_hit(
	unsigned kind,
	int index,
	struct kl_rect *rect)
{
	int hit;

	for (hit = 0; hit < test_app.hit_count; hit++) {
		if (test_app.hits[hit].kind == kind && test_app.hits[hit].index == index) {
			*rect = test_app.hits[hit].rect;
			return 1;
		}
	}
	return 0;
}

/* Gives the desktop's answer of one mount (none when path is NULL). */
static void
set_desktop_mount(
	const char *path,
	const char *type)
{
	struct kl_machine_mount mount;

	if (path == NULL) {
		fm_mounts_set(NULL, 0U);
		return;
	}
	memset(&mount, 0, sizeof(mount));
	snprintf(mount.path, sizeof(mount.path), "%s", path);
	snprintf(mount.type, sizeof(mount.type), "%s", type);
	fm_mounts_set(&mount, 1U);
}

/* Waits until the Servers section has this many rows. */
static void
wait_server_places(
	unsigned count)
{
	int64_t deadline;

	deadline = test_now_ms() + 15000;
	while (test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (count_server_places() == count)
			break;
		sleep_ms(10U);
	}
}

/* Makes a home folder of its own for one test. */
static void
set_home(
	const char *home)
{
	setenv("HOME", home, 1);
	setenv("XDG_CONFIG_HOME", home, 1);
	setenv("XDG_CACHE_HOME", home, 1);
	setenv("XDG_DATA_HOME", home, 1);
}

/*
 * A7: what a path is to the servers, on the table alone.  It runs before any
 * desktop answer, which stays for the rest of the program once given.
 */
static void
test_server_table(
	const char *work_dir)
{
	static const struct {
		const char *name;
		const char *suffix;
		int side;
	} cases[] = {
		{ "a7_mount", "/nas", FM_SIDE_MOUNT },
		{ "a7_mount_slash", "/nas/", FM_SIDE_MOUNT },
		{ "a7_mount_slashes", "/nas//", FM_SIDE_MOUNT },
		{ "a7_inside", "/nas/a/b.txt", FM_SIDE_READ_ONLY },
		{ "a7_hidden_name", "/nas/.hidden", FM_SIDE_READ_ONLY },
		{ "a7_three_dots_name", "/nas/...", FM_SIDE_READ_ONLY },
		{ "a7_dots_start_name", "/nas/..x", FM_SIDE_READ_ONLY },
		{ "a7_writable_inside", "/box/x", FM_SIDE_WRITABLE },
		{ "a7_writable_mount", "/box", FM_SIDE_MOUNT },
		{ "a7_other_name", "/nas2", FM_SIDE_ELSEWHERE },
		{ "a7_other_name_inside", "/nas2/x", FM_SIDE_ELSEWHERE },
		{ "a7_up_out", "/nas/../../x", FM_SIDE_ELSEWHERE },
		{ "a7_self_part", "/nas/./x", FM_SIDE_ELSEWHERE },
		{ "a7_up_end", "/nas/..", FM_SIDE_ELSEWHERE },
		{ "a7_self_end", "/nas/.", FM_SIDE_ELSEWHERE },
		{ "a7_up_inside", "/nas/a/../b", FM_SIDE_ELSEWHERE },
		{ "a7_above", "", FM_SIDE_ELSEWHERE }
	};
	struct fm_mounts_server servers[40];
	static char paths[40][64];
	char nas[256];
	char box[256];
	char path[512];
	char inner[320];
	char mount_of[512];
	const char *const cloud[] = { inner };
	size_t index;
	int served;
	int same;

	snprintf(nas, sizeof(nas), "%s/nas", work_dir);
	snprintf(box, sizeof(box), "%s/box", work_dir);
	memset(servers, 0, sizeof(servers));
	servers[0].path = nas;
	servers[0].writable = 0;
	servers[1].path = box;
	servers[1].writable = 1;
	fm_mounts_set_servers(servers, 2U);

	/* Before the desktop's first answer another mount could be inside: nothing is a server's. */
	snprintf(path, sizeof(path), "%s/nas/a", work_dir);
	check("a7_before_desktop", fm_mounts_server(path) == FM_SIDE_ELSEWHERE);
	set_desktop_mount(NULL, NULL);

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(path, sizeof(path), "%s%s", work_dir, cases[index].suffix);
		check(cases[index].name, fm_mounts_server(path) == cases[index].side);
	}
	check("a7_relative", fm_mounts_server("nas/a") == FM_SIDE_ELSEWHERE);
	check("a7_empty", fm_mounts_server("") == FM_SIDE_ELSEWHERE);
	check("a7_null", fm_mounts_server(NULL) == FM_SIDE_ELSEWHERE);

	/* The server counts as served and as one file system before the desktop lists it. */
	snprintf(path, sizeof(path), "%s/nas/a", work_dir);
	served = fm_mounts_served(path);
	check("a7_served", served == 1);
	snprintf(inner, sizeof(inner), "%s/nas/b", work_dir);
	same = fm_mounts_same(path, inner);
	check("a7_same_server", same == 1);
	snprintf(inner, sizeof(inner), "%s/home", work_dir);
	same = fm_mounts_same(path, inner);
	check("a7_differs_from_disk", same == 0);
	fm_mounts_of(path, mount_of, sizeof(mount_of));
	check("a7_mount_of", strcmp(mount_of, nas) == 0);
	snprintf(path, sizeof(path), "%s/nas2/a", work_dir);
	served = fm_mounts_served(path);
	check("a7_other_not_served", served == 0);

	/* The desktop's listing of the same mount changes nothing. */
	set_desktop_mount(nas, "userfs");
	check("a7_listed_mount", fm_mounts_server(nas) == FM_SIDE_MOUNT);
	snprintf(path, sizeof(path), "%s/nas/x", work_dir);
	check("a7_listed_inside", fm_mounts_server(path) == FM_SIDE_READ_ONLY);

	/* A deeper mount inside the server's is that mount's, not the server's. */
	snprintf(inner, sizeof(inner), "%s/nas/inner", work_dir);
	set_desktop_mount(inner, "ufs");
	check("a7_deeper_mount_itself", fm_mounts_server(inner) == FM_SIDE_ELSEWHERE);
	snprintf(path, sizeof(path), "%s/nas/inner/x", work_dir);
	check("a7_deeper_mount", fm_mounts_server(path) == FM_SIDE_ELSEWHERE);
	snprintf(path, sizeof(path), "%s/nas/other", work_dir);
	check("a7_beside_deeper", fm_mounts_server(path) == FM_SIDE_READ_ONLY);
	set_desktop_mount(NULL, NULL);

	/* So is a cloud drive inside it. */
	fm_mounts_set_cloud(cloud, 1U);
	snprintf(path, sizeof(path), "%s/nas/inner/x", work_dir);
	check("a7_cloud_inside", fm_mounts_server(path) == FM_SIDE_ELSEWHERE);
	fm_mounts_set_cloud(NULL, 0U);

	/* An empty table knows no server. */
	fm_mounts_set_servers(NULL, 0U);
	check("a7_empty_table", fm_mounts_server(nas) == FM_SIDE_ELSEWHERE);
	snprintf(path, sizeof(path), "%s/nas/a", work_dir);
	check("a7_empty_table_inside", fm_mounts_server(path) == FM_SIDE_ELSEWHERE);

	/* What names no mount below the root is not taken. */
	memset(servers, 0, sizeof(servers));
	servers[0].path = "";
	servers[1].path = "/";
	servers[2].path = "relative/x";
	servers[3].path = NULL;
	servers[4].path = nas;
	fm_mounts_set_servers(servers, 5U);
	check("a7_root_not_server", fm_mounts_server("/usr/bin") == FM_SIDE_ELSEWHERE);
	check("a7_relative_not_server", fm_mounts_server("relative/x") == FM_SIDE_ELSEWHERE);
	check("a7_good_one_taken", fm_mounts_server(nas) == FM_SIDE_MOUNT);

	/* No more than may be registered are kept. */
	memset(servers, 0, sizeof(servers));
	for (index = 0U; index < 40U; index++) {
		snprintf(paths[index], sizeof(paths[index]), "/srv/s%02u", (unsigned)index);
		servers[index].path = paths[index];
	}
	fm_mounts_set_servers(servers, 40U);
	check("a7_last_kept", fm_mounts_server("/srv/s31") == FM_SIDE_MOUNT);
	check("a7_over_dropped", fm_mounts_server("/srv/s32") == FM_SIDE_ELSEWHERE);
	fm_mounts_set_servers(NULL, 0U);
}

/*
 * A1: without a daemon, and with one that has no registration, there is no
 * Servers section and the window is the same to the pixel.
 */
static void
test_no_registration(
	struct kl_text *text,
	const char *work_dir,
	const char *shots)
{
	char home_dir[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	uint32_t *plain;
	size_t bytes;
	int64_t deadline;

	snprintf(home_dir, sizeof(home_dir), "%s/1", work_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	check("a1_mkdir", mkdir_p(local_dir) == 0);
	set_home(home_dir);
	set_desktop_mount(NULL, NULL);
	bytes = (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(uint32_t);
	plain = malloc(bytes);
	if (plain == NULL) {
		check("a1_memory", 0);
		return;
	}

	check("a1_app_plain", fm_app_init(&test_app, text, local_dir) == 0);
	pump(300U);
	check("a1_no_daemon_rows", count_server_places() == 0U);
	draw_frame();
	memcpy(plain, test_pixels, bytes);
	fm_app_release(&test_app);

	check("a1_srv_start", server_start(home_dir, "{\"mounts\":[]}") == 0);
	check("a1_app_empty", fm_app_init(&test_app, text, local_dir) == 0);
	deadline = test_now_ms() + 15000;
	while (server_calls() == 0U && test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		sleep_ms(10U);
	}
	check("a1_mounts_asked", server_calls() != 0U);
	pump(300U);
	check("a1_empty_rows", count_server_places() == 0U);
	draw_frame();
	check("a1_same_pixels", memcmp(plain, test_pixels, bytes) == 0);
	write_shot(shots, "servers-0.ppm");
	server_stop();
	fm_app_release(&test_app);
	free(plain);
}

/*
 * A2 to A4 and A6: the rows of two registrations, their marks, a list that
 * stays when nothing changed, and the rows gone with the daemon.
 */
static void
test_group_and_marks(
	struct kl_text *text,
	const char *work_dir,
	const char *shots)
{
	static const struct {
		const char *name;
		const char *state;
		unsigned mark;
		int quiet;
	} mounted_cases[] = {
		{ "a3_question", "\"phase\":\"question\"", FM_CLOUD_FAILED, 0 },
		{ "a3_failed", "\"phase\":\"failed\"", FM_CLOUD_FAILED, 0 },
		{ "a3_blocked", "\"phase\":\"connected\",\"blocked\":2", FM_CLOUD_FAILED, 0 },
		{ "a3_connecting", "\"phase\":\"connecting\"", FM_CLOUD_MOVING, 0 },
		{ "a3_pending", "\"phase\":\"connected\",\"pending\":1", FM_CLOUD_MOVING, 0 },
		{ "a3_offline", "\"phase\":\"offline\"", FM_CLOUD_NONE, 1 },
		{ "a3_offline_pending", "\"phase\":\"offline\",\"pending\":1", FM_CLOUD_MOVING, 0 },
		{ "a3_connected", "\"phase\":\"connected\"", FM_CLOUD_NONE, 0 },
		{ "a3_off", "\"phase\":\"off\"", FM_CLOUD_NONE, 0 },
		{ "a3_empty_phase", "\"phase\":\"\"", FM_CLOUD_NONE, 0 }
	};
	static const struct {
		const char *name;
		const char *state;
		unsigned mark;
	} unmounted_cases[] = {
		{ "a3_box_failed", "\"phase\":\"failed\"", FM_CLOUD_FAILED },
		{ "a3_box_question", "\"phase\":\"question\"", FM_CLOUD_FAILED },
		{ "a3_box_connecting", "\"phase\":\"connecting\"", FM_CLOUD_MOVING },
		{ "a3_box_off", "\"phase\":\"off\"", FM_CLOUD_NONE },
		{ "a3_box_offline", "\"phase\":\"offline\"", FM_CLOUD_NONE }
	};
	struct fm_cloud_place cloud;
	char home_dir[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	char nas[FM_PATH_MAX];
	char box[FM_PATH_MAX];
	char cloud_dir[FM_PATH_MAX];
	char inside[FM_PATH_MAX + 8];
	char mounts_json[4096];
	char accounts[512];
	char nas_accounts[512];
	const struct fm_place *place;
	struct kl_rect row;
	struct kl_rect rect;
	uint32_t *moving;
	size_t bytes;
	size_t index;
	int cloud_row;
	int nas_row;
	int box_row;
	int recents_row;
	int differs;
	int y;

	snprintf(home_dir, sizeof(home_dir), "%s/2", work_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	snprintf(nas, sizeof(nas), "%s/Servers/nas", home_dir);
	snprintf(box, sizeof(box), "%s/Servers/box", home_dir);
	snprintf(cloud_dir, sizeof(cloud_dir), "%s/Cloud/OneDrive", home_dir);
	check("a2_mkdir", mkdir_p(local_dir) == 0 && mkdir_p(nas) == 0 && mkdir_p(cloud_dir) == 0);
	set_home(home_dir);
	set_desktop_mount(nas, "userfs");

	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"smb\",\"name\":\"nas\",\"path\":\"%s\",\"mounted\":true},"
		 "{\"account\":\"a2\",\"service\":\"sftp\",\"name\":\"box\",\"path\":\"%s\",\"mounted\":false}]}", nas, box);
	check("a2_srv_start", server_start(home_dir, mounts_json) == 0);
	check("a2_app", fm_app_init(&test_app, text, local_dir) == 0);

	/* A cloud folder, so that the order of the groups is seen (no cloud daemon changes it here). */
	memset(&cloud, 0, sizeof(cloud));
	snprintf(cloud.path, sizeof(cloud.path), "%s", cloud_dir);
	fm_places_set_cloud(&test_app.places, &cloud, 1U);
	fm_places_init(&test_app.places, test_app.home);

	wait_server_places(2U);
	check("a2_two_rows", count_server_places() == 2U);
	cloud_row = find_place("OneDrive");
	nas_row = find_server_place("nas");
	box_row = find_server_place("box");
	recents_row = find_place("Recents");
	check("a2_order", cloud_row >= 0 && nas_row > cloud_row && box_row == nas_row + 1 && recents_row > box_row);
	if (nas_row >= 0 && box_row >= 0) {
		place = &test_app.places.items[nas_row];
		check("a2_nas_row", place->missing == 0 && place->quiet == 0 && place->server != 0 && place->location.kind == FM_LOCATION_FOLDER && strcmp(place->location.path, nas) == 0);
		place = &test_app.places.items[box_row];
		check("a2_box_row", place->missing == 1 && place->quiet == 1 && place->server != 0 && strcmp(place->location.path, box) == 0);
	}
	for (index = 0U; index < (size_t)test_app.places.count; index++) {
		place = &test_app.places.items[index];
		if (place->section == FM_SECTION_LOCATIONS)
			check("a2_nas_not_location", strcmp(place->location.path, nas) != 0);
	}

	/* No "writable" told means read only; the daemon's word on writing is not there yet. */
	snprintf(inside, sizeof(inside), "%s/x", nas);
	check("a2_read_only", fm_mounts_server(inside) == FM_SIDE_READ_ONLY);
	snprintf(inside, sizeof(inside), "%s/x", box);
	check("a2_unmounted_elsewhere", fm_mounts_server(inside) == FM_SIDE_ELSEWHERE);

	draw_frame();
	check("a2_nas_hit", find_hit(FM_HIT_PLACE, nas_row, &rect) == 1);
	check("a2_box_hit", find_hit(FM_HIT_PLACE, box_row, &rect) == 1);

	/* A3: each state of the mounted server's account; the other account stays failed. */
	for (index = 0U; index < sizeof(mounted_cases) / sizeof(mounted_cases[0]); index++) {
		snprintf(accounts, sizeof(accounts), "{\"id\":\"a1\",%s},{\"id\":\"a2\",\"phase\":\"failed\"}", mounted_cases[index].state);
		check(mounted_cases[index].name, send_and_wait(accounts) == 1);
		nas_row = find_server_place("nas");
		box_row = find_server_place("box");
		if (nas_row < 0 || box_row < 0) {
			check(mounted_cases[index].name, 0);
			continue;
		}
		place = &test_app.places.items[nas_row];
		check(mounted_cases[index].name, place->mark == mounted_cases[index].mark && place->quiet == mounted_cases[index].quiet);
		check("a3_other_account", test_app.places.items[box_row].mark == FM_CLOUD_FAILED && test_app.places.items[box_row].quiet == 1);
	}

	/* The same for the server not mounted, which stays quiet whatever its mark. */
	for (index = 0U; index < sizeof(unmounted_cases) / sizeof(unmounted_cases[0]); index++) {
		snprintf(accounts, sizeof(accounts), "{\"id\":\"a1\",\"phase\":\"connected\"},{\"id\":\"a2\",%s}", unmounted_cases[index].state);
		check(unmounted_cases[index].name, send_and_wait(accounts) == 1);
		box_row = find_server_place("box");
		if (box_row < 0) {
			check(unmounted_cases[index].name, 0);
			continue;
		}
		place = &test_app.places.items[box_row];
		check(unmounted_cases[index].name, place->mark == unmounted_cases[index].mark && place->quiet == 1);
	}

	/* An account the status does not have leaves the row plain. */
	check("a3_no_account_sent", send_and_wait("{\"id\":\"zz\",\"phase\":\"failed\"}") == 1);
	nas_row = find_server_place("nas");
	box_row = find_server_place("box");
	if (nas_row >= 0 && box_row >= 0) {
		check("a3_no_account_nas", test_app.places.items[nas_row].mark == FM_CLOUD_NONE && test_app.places.items[nas_row].quiet == 0);
		check("a3_no_account_box", test_app.places.items[box_row].mark == FM_CLOUD_NONE && test_app.places.items[box_row].quiet == 1);
	}

	/* The mark is drawn at the right of its row. */
	bytes = (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(uint32_t);
	moving = malloc(bytes);
	if (moving != NULL) {
		check("a3_moving_sent", send_and_wait("{\"id\":\"a1\",\"phase\":\"connecting\"}") == 1);
		draw_frame();
		memcpy(moving, test_pixels, bytes);
		check("a3_idle_sent", send_and_wait("{\"id\":\"a1\",\"phase\":\"connected\"}") == 1);
		draw_frame();
		nas_row = find_server_place("nas");
		differs = 0;
		if (nas_row >= 0 && find_hit(FM_HIT_PLACE, nas_row, &row) == 1) {
			for (y = row.y; y < row.y + row.height; y++) {
				if (memcmp(moving + y * TEST_WIDTH + row.x + row.width - 24, test_pixels + y * TEST_WIDTH + row.x + row.width - 24, 16U * sizeof(uint32_t)) != 0)
					differs = 1;
			}
		}
		check("a3_mark_drawn", differs == 1);
		free(moving);
	}

	/* A4: the same status and the same mounts rebuild nothing. */
	snprintf(nas_accounts, sizeof(nas_accounts), "{\"id\":\"a1\",\"phase\":\"connected\"},{\"id\":\"a2\",\"phase\":\"off\"}");
	check("a4_set", send_and_wait(nas_accounts) == 1);
	test_app.dirty = 0;
	server_status(nas_accounts);
	pump(500U);
	check("a4_same_status_quiet", test_app.dirty == 0);
	snprintf(accounts, sizeof(accounts), "{\"id\":\"a1\",\"phase\":\"connected\",\"last\":5},{\"id\":\"a2\",\"phase\":\"off\"}");
	test_app.dirty = 0;
	check("a4_asked_again", send_and_wait(accounts) == 1);
	check("a4_same_mounts_quiet", test_app.dirty == 0);

	/* The pictures: both rows, with the connected one and the one that is off. */
	draw_frame();
	write_shot(shots, "servers-2.ppm");

	/* A6: the daemon stops; the rows and their title go, and nothing is a server's. */
	server_stop();
	wait_server_places(0U);
	pump(200U);
	check("a6_rows_gone", count_server_places() == 0U);
	snprintf(inside, sizeof(inside), "%s/x", nas);
	check("a6_elsewhere", fm_mounts_server(inside) == FM_SIDE_ELSEWHERE);
	check("a6_mount_back_in_locations", find_place("nas") >= 0 && test_app.places.items[find_place("nas")].section == FM_SECTION_LOCATIONS);
	fm_app_release(&test_app);
}

/*
 * A5: a favorite folder on a server is asked about neither when the list is
 * taken, drawn, hovered over nor right clicked, and is not pale; with the
 * server gone, one that is not there is pale.
 */
static void
test_nothing_is_asked(
	struct kl_text *text,
	const char *work_dir)
{
	struct fm_context context;
	struct fm_event event;
	char home_dir[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	char nas[FM_PATH_MAX];
	char photos[FM_PATH_MAX + 16];
	char missing[FM_PATH_MAX + 16];
	char config_dir[FM_PATH_MAX];
	char sidebar[FM_PATH_MAX + 16];
	char mounts_json[4096];
	struct kl_rect rect;
	struct stat status;
	FILE *out;
	int photos_row;
	int missing_row;
	int nas_row;

	snprintf(home_dir, sizeof(home_dir), "%s/5", work_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	snprintf(nas, sizeof(nas), "%s/Servers/nas", home_dir);
	snprintf(photos, sizeof(photos), "%s/Photos", nas);
	snprintf(missing, sizeof(missing), "%s/Gone", nas);
	snprintf(config_dir, sizeof(config_dir), "%s/files", home_dir);
	snprintf(sidebar, sizeof(sidebar), "%s/sidebar", config_dir);
	check("a5_mkdir", mkdir_p(local_dir) == 0 && mkdir_p(photos) == 0 && mkdir_p(config_dir) == 0);
	out = fopen(sidebar, "w");
	check("a5_sidebar", out != NULL);
	if (out != NULL) {
		fprintf(out, "%s\n%s\n", photos, missing);
		fclose(out);
	}
	set_home(home_dir);

	/* The desktop answered, and does not list the server's mount yet. */
	set_desktop_mount(NULL, NULL);
	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"smb\",\"name\":\"nas\",\"path\":\"%s\",\"mounted\":true}]}", nas);
	check("a5_srv_start", server_start(home_dir, mounts_json) == 0);
	check("a5_app", fm_app_init(&test_app, text, local_dir) == 0);
	wait_server_places(1U);
	check("a5_row", count_server_places() == 1U);

	/* The counter counts what it should. */
	watch_reset(nas);
	(void)stat(photos, &status);
	check("a5_counter_counts", watch_get() == 1U);

	/* The list rebuilt by the daemon's answers, drawing, hovering and a right click. */
	watch_reset(nas);
	check("a5_rebuild", send_and_wait("{\"id\":\"a1\",\"phase\":\"connected\",\"pending\":2}") == 1);
	draw_frame();
	photos_row = find_place("Photos");
	missing_row = find_place("Gone");
	nas_row = find_server_place("nas");
	check("a5_rows_found", photos_row >= 0 && missing_row >= 0 && nas_row >= 0);
	if (photos_row >= 0 && missing_row >= 0 && nas_row >= 0) {
		check("a5_favorite_not_pale", test_app.places.items[photos_row].missing == 0);
		check("a5_missing_favorite_not_pale", test_app.places.items[missing_row].missing == 0);
		memset(&event, 0, sizeof(event));
		event.type = FM_EVENT_MOTION;
		if (find_hit(FM_HIT_PLACE, nas_row, &rect) == 1) {
			event.x = rect.x + 40;
			event.y = rect.y + 8;
			fm_ui_event(&test_app, &event);
			draw_frame();
		}
		if (find_hit(FM_HIT_PLACE, photos_row, &rect) == 1) {
			event.x = rect.x + 40;
			event.y = rect.y + 8;
			fm_ui_event(&test_app, &event);
			draw_frame();
		}
		memset(&event, 0, sizeof(event));
		event.type = FM_EVENT_BUTTON;
		event.button = FM_BUTTON_RIGHT;
		event.pressed = 1;
		if (find_hit(FM_HIT_PLACE, nas_row, &rect) == 1) {
			event.x = rect.x + 40;
			event.y = rect.y + 8;
			fm_ui_event(&test_app, &event);
			memset(&context, 0, sizeof(context));
			fm_ui_context(&test_app, &context);
			check("a5_context", test_app.context_where == FM_CONTEXT_PLACE && test_app.context_place == nas_row && context.count != 0U);
		}
		pump(300U);
		draw_frame();
	}
	check("a5_nothing_asked", watch_get() == 0U);

	/* The server disconnected: what is not there is pale. */
	server_mounts(NULL, 0);
	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"smb\",\"name\":\"nas\",\"path\":\"%s\",\"mounted\":false}]}", nas);
	server_mounts(mounts_json, 0);
	check("a5_disconnected_sent", send_and_wait("{\"id\":\"a1\",\"phase\":\"off\"}") == 1);
	photos_row = find_place("Photos");
	missing_row = find_place("Gone");
	check("a5_disconnected_rows", photos_row >= 0 && missing_row >= 0);
	if (photos_row >= 0 && missing_row >= 0) {
		check("a5_there_not_pale", test_app.places.items[photos_row].missing == 0);
		check("a5_gone_pale", test_app.places.items[missing_row].missing == 1);
	}

	server_stop();
	fm_app_release(&test_app);
}

/*
 * A8: answers that cannot be read leave the last list, entries that cannot
 * be shown are passed over, and no more than may be registered are shown.
 */
static void
test_bad_answers(
	struct kl_text *text,
	const char *work_dir)
{
	static char many[TEST_JSON_ROOM];
	char home_dir[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	char nas[FM_PATH_MAX];
	char mounts_json[4096];
	char inside[FM_PATH_MAX + 8];
	size_t used;
	unsigned index;

	snprintf(home_dir, sizeof(home_dir), "%s/8", work_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	snprintf(nas, sizeof(nas), "%s/Servers/nas", home_dir);
	check("a8_mkdir", mkdir_p(local_dir) == 0 && mkdir_p(nas) == 0);
	set_home(home_dir);
	set_desktop_mount(NULL, NULL);
	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"smb\",\"name\":\"nas\",\"path\":\"%s\",\"mounted\":true,\"writable\":true}]}", nas);
	check("a8_srv_start", server_start(home_dir, mounts_json) == 0);
	check("a8_app", fm_app_init(&test_app, text, local_dir) == 0);
	wait_server_places(1U);
	check("a8_row", count_server_places() == 1U);
	snprintf(inside, sizeof(inside), "%s/x", nas);
	check("a8_writable", fm_mounts_server(inside) == FM_SIDE_WRITABLE);

	/* Broken text, an error, a shape that is not the list: the list stays. */
	server_mounts("{\"mounts\":[{\"account\":", 0);
	check("a8_broken_sent", send_and_wait("{\"id\":\"a1\",\"phase\":\"off\",\"last\":1}") == 1);
	check("a8_broken_stays", count_server_places() == 1U);
	server_mounts(NULL, ENOENT);
	check("a8_error_sent", send_and_wait("{\"id\":\"a1\",\"phase\":\"off\",\"last\":2}") == 1);
	check("a8_error_stays", count_server_places() == 1U);
	server_mounts("{\"other\":[]}", 0);
	check("a8_shape_sent", send_and_wait("{\"id\":\"a1\",\"phase\":\"off\",\"last\":3}") == 1);
	check("a8_shape_stays", count_server_places() == 1U);
	check("a8_still_writable", fm_mounts_server(inside) == FM_SIDE_WRITABLE);

	/* Entries without what a row needs, and one that is no object, are passed over. */
	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[7,{\"account\":\"b1\",\"name\":\"nopath\",\"mounted\":true},"
		 "{\"account\":\"b2\",\"name\":\"\",\"path\":\"/x\",\"mounted\":true},"
		 "{\"name\":\"noaccount\",\"path\":\"/y\",\"mounted\":true},"
		 "{\"account\":\"b3\",\"name\":\"relative\",\"path\":\"rel\",\"mounted\":true},"
		 "{\"account\":\"0123456789012345678901234567890123456789\",\"name\":\"long\",\"path\":\"/z\",\"mounted\":true},"
		 "{\"account\":\"a1\",\"name\":\"nas\",\"path\":\"%s\",\"mounted\":true}]}", nas);
	server_mounts(mounts_json, 0);
	check("a8_partial_sent", send_and_wait("{\"id\":\"a1\",\"phase\":\"off\",\"last\":4}") == 1);
	check("a8_partial_rows", count_server_places() == 1U && find_server_place("nas") >= 0);
	check("a8_read_only_without_word", fm_mounts_server(inside) == FM_SIDE_READ_ONLY);

	/* Forty registrations: the thirty-two that may be are shown. */
	used = (size_t)snprintf(many, sizeof(many), "{\"mounts\":[");
	for (index = 0U; index < 40U; index++) {
		used += (size_t)snprintf(many + used, sizeof(many) - used,
					 "%s{\"account\":\"c%02u\",\"name\":\"s%02u\",\"path\":\"/srv/s%02u\",\"mounted\":false}",
					 index == 0U ? "" : ",", index, index, index);
	}
	(void)snprintf(many + used, sizeof(many) - used, "]}");
	server_mounts(many, 0);
	check("a8_many_sent", send_and_wait("{\"id\":\"a1\",\"phase\":\"off\",\"last\":5}") == 1);
	check("a8_thirty_two", count_server_places() == 32U);
	check("a8_first_and_last", find_server_place("s00") >= 0 && find_server_place("s31") >= 0 && find_server_place("s32") < 0);
	check("a8_locations_kept", find_place("Recents") >= 0 && find_place("Trash") >= 0 && find_place("Computer") >= 0);
	draw_frame();

	server_stop();
	fm_app_release(&test_app);
}

/* Host stubs for what is not tested here (settings, recent files, processes, previews). */
struct kl_settings *kl_settings_open(struct wl_display *d, const char *a) { UNUSED_PARAMETER(d); UNUSED_PARAMETER(a); return NULL; }
void kl_settings_close(struct kl_settings *s) { UNUSED_PARAMETER(s); }
int kl_settings_dispatch(struct kl_settings *s) { UNUSED_PARAMETER(s); return 0; }
int kl_settings_get_int(const struct kl_settings *s, const char *k, int f) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); return f; }
int kl_settings_set_int(struct kl_settings *s, const char *k, int v, uint32_t *r) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(v); UNUSED_PARAMETER(r); return 0; }
int kl_settings_get(const struct kl_settings *s, const char *k, char *v, size_t sz, unsigned *fl) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(v); UNUSED_PARAMETER(sz); if (fl != NULL) *fl = 0U; return ENOENT; }
int kl_settings_set(struct kl_settings *s, const char *k, const char *v, uint32_t *r) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(v); UNUSED_PARAMETER(r); return 0; }
int kl_settings_reset(struct kl_settings *s, const char *k, uint32_t *r) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(k); UNUSED_PARAMETER(r); return 0; }
int kl_settings_watch(struct kl_settings *s, const char *p, kl_settings_watch_fn fn, void *d, unsigned *w) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(p); UNUSED_PARAMETER(fn); UNUSED_PARAMETER(d); if (w != NULL) *w = 0U; return 0; }
void kl_settings_unwatch(struct kl_settings *s, unsigned w) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(w); }
int kl_settings_take_result(struct kl_settings *s, uint32_t *r, int *e) { UNUSED_PARAMETER(s); UNUSED_PARAMETER(r); UNUSED_PARAMETER(e); return 0; }
int kl_recent_list(struct kl_recent_item *it, size_t c, size_t *n) { UNUSED_PARAMETER(it); UNUSED_PARAMETER(c); *n = 0U; return 0; }
int kl_recent_add(const char *p, const char *a) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(a); return 0; }
int kl_recent_keep(int *k) { if (k != NULL) *k = 1; return 0; }
int kl_recent_clear(void) { return 0; }
int kl_process_start(struct kl_app *a, const struct kl_process_options *o, struct kl_process **p) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(o); *p = NULL; return ENOENT; }
int kl_process_read_line(struct kl_process *p, unsigned s, char *l, size_t z) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(s); UNUSED_PARAMETER(l); UNUSED_PARAMETER(z); return 0; }
unsigned kl_process_exit(const struct kl_process *p, int *c) { UNUSED_PARAMETER(p); if (c != NULL) *c = 0; return KL_PROCESS_EXITED; }
int kl_process_kill(struct kl_process *p, unsigned h) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(h); return 0; }
void kl_process_close(struct kl_process *p) { UNUSED_PARAMETER(p); }
unsigned kl_appearance_get(const struct kl_appearance *a) { UNUSED_PARAMETER(a); return KL_APPEARANCE_LIGHT; }
int kl_launch(struct kl_app *a, const struct kl_launch_options *o) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(o); return 0; }
uint64_t kl_clock_us(void) { return (uint64_t)test_now_ms() * 1000ULL; }
int kl_app_post(struct kl_app *a, uint32_t c, void *d) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(c); UNUSED_PARAMETER(d); return 0; }

int preview_start_open(int input, const char *output, const struct preview_request *request, uint64_t limit_ms, struct preview_job *job) { UNUSED_PARAMETER(output); UNUSED_PARAMETER(request); UNUSED_PARAMETER(limit_ms); UNUSED_PARAMETER(job); (void)close(input); return ENOENT; }
uint64_t preview_limit_ms(int input) { UNUSED_PARAMETER(input); return PREVIEW_LIMIT_MS; }
int preview_poll(struct preview_job *job) { UNUSED_PARAMETER(job); return 1; }
int preview_wait(struct preview_job *job) { UNUSED_PARAMETER(job); return 0; }
int preview_picture(const char *input, const struct preview_request *request, struct preview_picture *picture) { UNUSED_PARAMETER(input); UNUSED_PARAMETER(request); UNUSED_PARAMETER(picture); return ENOENT; }
int preview_picture_begin(const char *input, const struct preview_request *request, struct preview_pending *pending) { UNUSED_PARAMETER(input); UNUSED_PARAMETER(request); UNUSED_PARAMETER(pending); return ENOENT; }
int preview_picture_follow(struct preview_pending *pending, struct preview_picture *picture, int *error) { UNUSED_PARAMETER(pending); UNUSED_PARAMETER(picture); if (error != NULL) *error = ENOENT; return 1; }
void preview_picture_cancel(struct preview_pending *pending) { UNUSED_PARAMETER(pending); }
int preview_status_error(int status) { UNUSED_PARAMETER(status); return 0; }
void preview_picture_release(struct preview_picture *picture) { UNUSED_PARAMETER(picture); }
int preview_info_read(int input, struct preview_info *info) { UNUSED_PARAMETER(input); UNUSED_PARAMETER(info); return ENOTSUP; }

/* Runs the tests. */
int
main(
	int argc,
	char **argv)
{
	struct kl_text text;
	const char *shots;
	int error;

	if (argc < 4) {
		fprintf(stderr, "usage: %s FONT FALLBACK WORKDIR [SHOTDIR]\n", argv[0]);
		return 2;
	}
	shots = NULL;
	if (argc > 4)
		shots = argv[4];

	setenv("TZ", "UTC", 1);
	tzset();

	test_pixels = calloc((size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, sizeof(uint32_t));
	if (test_pixels == NULL)
		return 2;
	if (kl_canvas_init(&test_canvas, test_pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT) != 0)
		return 2;
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "files-servers: FAIL (fonts)\n");
		return 2;
	}
	fm_palette_set();

	test_server_table(argv[3]);
	test_no_registration(&text, argv[3], shots);
	test_group_and_marks(&text, argv[3], shots);
	test_nothing_is_asked(&text, argv[3]);
	test_bad_answers(&text, argv[3]);

	kl_text_close(&text);
	kl_canvas_release(&test_canvas);
	free(test_pixels);

	printf("files-servers: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("files-servers: FAIL (%u)\n", test_failures);
		return 1;
	}
	printf("files-servers: PASS\n");
	return 0;
}
