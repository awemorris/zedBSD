/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Files' Servers group: the sidebar rows of the registrations
 * Remote Files' daemon tells, their marks, the mounted servers in the table of
 * mounts, that no file system under a server's mount is asked about, and how
 * a row opens, connects and disconnects its server.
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

/* The control opcodes of MOUNTS, CONNECT and DISCONNECT, as Remote Files' daemon has them. */
#define TEST_OP_MOUNTS		258U
#define TEST_OP_CONNECT		273U
#define TEST_OP_DISCONNECT	274U

/* The window program of Remote Files. */
#define TEST_REMOTEFILES	"/usr/bin/remotefiles"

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
	unsigned connect_calls;
	unsigned disconnect_calls;
	char connect_json[256];
	char disconnect_json[256];
	char disconnect_reply[128];
	int connect_error;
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

/* The programs started: how many, and the last one's path. */
static unsigned spawn_calls;
static char spawn_path[256];

/* The two servers' folders of the opening tests, and the status' sequence number. */
static char open_nas[FM_PATH_MAX];
static char open_box[FM_PATH_MAX];
static unsigned open_sequence;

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
static unsigned connect_calls(void);
static unsigned disconnect_calls(void);
static void wait_connects(unsigned count);
static void wait_disconnects(unsigned count);
static int disconnect_json_has(const char *part);
static void server_disconnect_reply(const char *reply);
static int two_servers(const char *nas_state, int nas_mounted, const char *box_state, int box_mounted);
static void press_at(int x, int y, uint32_t button);
static int press_server(const char *label, uint32_t button);
static int press_eject(const char *label);
static int menu_row(const char *server, const char *label, unsigned *action, int *enabled);
static void go(const char *path);
static int shows(const char *path);
static int message_is(const char *text);
static int drag_to_server(const char *name, const char *server);
static int move_to_row(const char *server, unsigned *action);
static void writable_servers(const char *box_member);
static void test_move_to(const char *local_dir);
static int items_row(const char *label, int *enabled);
static void test_trash_rows(const char *local_dir);
static void test_open_and_disconnect(struct kl_text *text, const char *work_dir);
static void test_disconnect(void);
static void test_unsent(void);
static void test_rows_and_drop(const char *local_dir);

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
			if (req.op == TEST_OP_CONNECT) {
				test_server.connect_calls++;
				snprintf(test_server.connect_json, sizeof(test_server.connect_json), "%.*s", (int)req.length, req.json);
				if (test_server.connect_error != 0)
					(void)ol_control_server_reply_error(test_server.server, req.client_id, req.request, test_server.connect_error);
				else
					(void)ol_control_server_reply(test_server.server, req.client_id, OL_OP_RESULT, req.request, "{}", 2U);
			} else if (req.op == TEST_OP_DISCONNECT) {
				test_server.disconnect_calls++;
				snprintf(test_server.disconnect_json, sizeof(test_server.disconnect_json), "%.*s", (int)req.length, req.json);
				(void)ol_control_server_reply(test_server.server, req.client_id, OL_OP_RESULT, req.request,
							      test_server.disconnect_reply, strlen(test_server.disconnect_reply));
			} else if (req.op == TEST_OP_MOUNTS) {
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
	test_server.connect_calls = 0U;
	test_server.disconnect_calls = 0U;
	test_server.connect_error = 0;
	snprintf(test_server.disconnect_reply, sizeof(test_server.disconnect_reply), "{\"busy\":0,\"pending\":0}");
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

	/* The mark is drawn at the right of its row, left of a mounted server's eject button. */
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
				if (memcmp(moving + y * TEST_WIDTH + row.x + row.width - 48, test_pixels + y * TEST_WIDTH + row.x + row.width - 48, 16U * sizeof(uint32_t)) != 0)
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

/* How many CONNECT requests came. */
static unsigned
connect_calls(void)
{
	unsigned calls;

	(void)pthread_mutex_lock(&test_server.lock);
	calls = test_server.connect_calls;
	(void)pthread_mutex_unlock(&test_server.lock);
	return calls;
}

/* How many DISCONNECT requests came. */
static unsigned
disconnect_calls(void)
{
	unsigned calls;

	(void)pthread_mutex_lock(&test_server.lock);
	calls = test_server.disconnect_calls;
	(void)pthread_mutex_unlock(&test_server.lock);
	return calls;
}

/* Waits for this many CONNECT requests, then for their answers. */
static void
wait_connects(
	unsigned count)
{
	int64_t deadline;

	deadline = test_now_ms() + 15000;
	while (test_now_ms() < deadline && connect_calls() < count) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		sleep_ms(10U);
	}
	pump(500U);
}

/* Waits for this many DISCONNECT requests, then for their answers. */
static void
wait_disconnects(
	unsigned count)
{
	int64_t deadline;

	deadline = test_now_ms() + 15000;
	while (test_now_ms() < deadline && disconnect_calls() < count) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		sleep_ms(10U);
	}
	pump(500U);
}

/* Tells whether the last DISCONNECT's text holds a part. */
static int
disconnect_json_has(
	const char *part)
{
	int has;

	(void)pthread_mutex_lock(&test_server.lock);
	has = strstr(test_server.disconnect_json, part) != NULL;
	(void)pthread_mutex_unlock(&test_server.lock);
	return has;
}

/* Changes what DISCONNECT answers. */
static void
server_disconnect_reply(
	const char *reply)
{
	(void)pthread_mutex_lock(&test_server.lock);
	snprintf(test_server.disconnect_reply, sizeof(test_server.disconnect_reply), "%s", reply);
	(void)pthread_mutex_unlock(&test_server.lock);
}

/* One status and list of the two servers; waits until the window has them. */
static int
two_servers(
	const char *nas_state,
	int nas_mounted,
	const char *box_state,
	int box_mounted)
{
	char mounts_json[4096];
	char status[1024];

	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"smb\",\"name\":\"nas\",\"path\":\"%s\",\"mounted\":%s},"
		 "{\"account\":\"a2\",\"service\":\"sftp\",\"name\":\"box\",\"path\":\"%s\",\"mounted\":%s}]}",
		 open_nas, nas_mounted != 0 ? "true" : "false", open_box, box_mounted != 0 ? "true" : "false");
	server_mounts(mounts_json, 0);
	open_sequence++;
	snprintf(status, sizeof(status), "{\"id\":\"a1\",%s,\"last\":%u},{\"id\":\"a2\",%s,\"last\":%u}",
		 nas_state, open_sequence, box_state, open_sequence);
	return send_and_wait(status);
}

/* Presses and releases a button at a point. */
static void
press_at(
	int x,
	int y,
	uint32_t button)
{
	struct fm_event event;

	memset(&event, 0, sizeof(event));
	event.type = FM_EVENT_BUTTON;
	event.button = button;
	event.pressed = 1;
	event.x = x;
	event.y = y;
	event.time = (uint64_t)test_now_ms();
	fm_ui_event(&test_app, &event);
	event.pressed = 0;
	fm_ui_event(&test_app, &event);
	fm_ui_tick(&test_app, (uint64_t)test_now_ms());
}

/* Presses a button on a server's row; 0 when the row is not drawn. */
static int
press_server(
	const char *label,
	uint32_t button)
{
	struct kl_rect rect;
	int row;

	draw_frame();
	row = find_server_place(label);
	if (row < 0 || find_hit(FM_HIT_PLACE, row, &rect) != 1)
		return 0;
	press_at(rect.x + 40, rect.y + rect.height / 2, button);
	return 1;
}

/* Presses a server's eject button; 0 when the row has none. */
static int
press_eject(
	const char *label)
{
	struct kl_rect rect;
	int row;

	draw_frame();
	row = find_server_place(label);
	if (row < 0 || find_hit(FM_HIT_BUTTON, FM_BUTTON_EJECT_PLACE + row, &rect) != 1)
		return 0;
	press_at(rect.x + rect.width / 2, rect.y + rect.height / 2, FM_BUTTON_LEFT);
	return 1;
}

/* The row with a label of the context menu a right click on a server's row opens; 0 when there is none. */
static int
menu_row(
	const char *server,
	const char *label,
	unsigned *action,
	int *enabled)
{
	struct fm_context context;
	unsigned index;
	int pressed;

	pressed = press_server(server, FM_BUTTON_RIGHT);
	if (pressed == 0)
		return 0;
	memset(&context, 0, sizeof(context));
	fm_ui_context(&test_app, &context);
	for (index = 0U; index < context.count; index++) {
		if (strcmp(context.rows[index].label, label) == 0) {
			/* The number of a row that acts is its action above 1000. */
			*action = context.rows[index].id - 1000U;
			*enabled = context.rows[index].enabled;
			return 1;
		}
	}
	return 0;
}

/* Goes to a folder in the tab shown. */
static void
go(
	const char *path)
{
	struct fm_location location;

	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_FOLDER;
	snprintf(location.path, sizeof(location.path), "%s", path);
	fm_ui_go(&test_app, &location);
}

/* Tells whether the tab shown is at a folder. */
static int
shows(
	const char *path)
{
	const struct fm_tab *tab;

	tab = fm_ui_tab(&test_app);
	return strcmp(tab->history[tab->history_index].location.path, path) == 0;
}

/* Tells whether the status pill says a text. */
static int
message_is(
	const char *text)
{
	return strcmp(test_app.message, text) == 0;
}

/* Drags an item of the folder shown onto a server's row; 0 when either is not drawn. */
static int
drag_to_server(
	const char *name,
	const char *server)
{
	struct fm_event event;
	struct kl_rect item;
	struct kl_rect rect;
	const struct fm_tab *tab;
	size_t index;
	int found;
	int row;

	draw_frame();
	tab = fm_ui_tab(&test_app);
	found = -1;
	for (index = 0U; index < tab->listing.count; index++) {
		if (strcmp(tab->listing.entries[index].name, name) == 0)
			found = (int)index;
	}
	row = find_server_place(server);
	if (found < 0 || row < 0 ||
	    find_hit(FM_HIT_ITEM, found, &item) != 1 || find_hit(FM_HIT_PLACE, row, &rect) != 1)
		return 0;

	memset(&event, 0, sizeof(event));
	event.type = FM_EVENT_BUTTON;
	event.button = FM_BUTTON_LEFT;
	event.pressed = 1;
	event.x = item.x + item.width / 2;
	event.y = item.y + item.height / 2;
	event.time = (uint64_t)test_now_ms();
	fm_ui_event(&test_app, &event);
	event.type = FM_EVENT_MOTION;
	event.x -= 24;
	fm_ui_event(&test_app, &event);
	draw_frame();
	event.x = rect.x + 40;
	event.y = rect.y + rect.height / 2;
	fm_ui_event(&test_app, &event);
	draw_frame();
	event.type = FM_EVENT_BUTTON;
	event.pressed = 0;
	fm_ui_event(&test_app, &event);
	pump(300U);
	return 1;
}

/* Lists nas mounted and writable and box with the members given; waits until the window has them. */
static void
writable_servers(
	const char *box_member)
{
	char mounts_json[4096];
	char status[512];

	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"smb\",\"name\":\"nas\",\"path\":\"%s\",\"mounted\":true,\"writable\":true},"
		 "{\"account\":\"a2\",\"service\":\"sftp\",\"name\":\"box\",\"path\":\"%s\",%s}]}",
		 open_nas, open_box, box_member);
	server_mounts(mounts_json, 0);
	open_sequence++;
	snprintf(status, sizeof(status), "{\"id\":\"a1\",\"phase\":\"connected\",\"last\":%u},{\"id\":\"a2\",\"phase\":\"connected\",\"last\":%u}",
		 open_sequence, open_sequence);
	check("m_listed", send_and_wait(status) == 1);
}

/* The Move To row named after a server, for the first item of the folder shown; 0 when there is none. */
static int
move_to_row(
	const char *server,
	unsigned *action)
{
	struct fm_context context;
	unsigned index;

	draw_frame();
	press_at(0, 0, FM_BUTTON_LEFT);
	memset(&context, 0, sizeof(context));
	test_app.context_where = FM_CONTEXT_ITEMS;
	fm_select_only(fm_ui_tab(&test_app), 0);
	fm_ui_context(&test_app, &context);
	for (index = 0U; index < context.count; index++) {
		if (strcmp(context.rows[index].label, server) == 0) {
			*action = context.rows[index].id - 1000U;
			return 1;
		}
	}
	return 0;
}

/* A writable mounted server is a destination of Move To; the others are not. */
static void
test_move_to(
	const char *local_dir)
{
	struct stat status;
	char folder[FM_PATH_MAX + 8];
	char source[FM_PATH_MAX + 32];
	char moved[FM_PATH_MAX + 16];
	unsigned action;
	unsigned index;
	FILE *file;

	snprintf(folder, sizeof(folder), "%s/move", local_dir);
	snprintf(source, sizeof(source), "%s/move/moved.txt", local_dir);
	snprintf(moved, sizeof(moved), "%s/moved.txt", open_nas);
	check("m_mkdir", mkdir_p(folder) == 0);
	file = fopen(source, "w");
	check("m_write", file != NULL && fputs("move", file) >= 0 && fclose(file) == 0);
	go(folder);
	for (index = 0U; index < 300U && fm_ui_tab(&test_app)->listing.count != 1U; index++)
		pump(20U);
	check("m_listing", fm_ui_tab(&test_app)->listing.count == 1U);

	/* Read only, then not mounted though it would take changes: no row. */
	writable_servers("\"mounted\":true");
	check("m_read_only", move_to_row("box", &action) == 0);
	check("m_writable", move_to_row("nas", &action) == 1);
	writable_servers("\"mounted\":false,\"writable\":true");
	check("m_not_mounted", move_to_row("box", &action) == 0);
	writable_servers("\"mounted\":true,\"writable\":true");
	check("m_both", move_to_row("box", &action) == 1);

	/* The folder shown is left out. */
	go(open_nas);
	for (index = 0U; index < 300U && fm_ui_tab(&test_app)->listing.count == 0U; index++)
		pump(20U);
	check("m_shown_left_out", move_to_row("nas", &action) == 0);

	/* The row moves the selection to the server's folder. */
	go(folder);
	for (index = 0U; index < 300U && fm_ui_tab(&test_app)->listing.count != 1U; index++)
		pump(20U);
	check("m_row", move_to_row("nas", &action) == 1);
	(void)fm_ui_context_action(&test_app, action);
	for (index = 0U; index < 300U && (stat(moved, &status) != 0 || stat(source, &status) == 0); index++)
		pump(20U);
	check("m_moved", stat(moved, &status) == 0 && status.st_size == 4 && stat(source, &status) != 0);
}

/* The row with a label of the menu of the selected items; 0 when there is none. */
static int
items_row(
	const char *label,
	int *enabled)
{
	struct fm_context context;
	unsigned index;

	draw_frame();
	memset(&context, 0, sizeof(context));
	test_app.context_where = FM_CONTEXT_ITEMS;
	fm_ui_context(&test_app, &context);
	for (index = 0U; index < context.count; index++) {
		if (strcmp(context.rows[index].label, label) == 0) {
			*enabled = context.rows[index].enabled;
			return 1;
		}
	}
	return 0;
}

/* C17: a selection all on servers offers Delete Immediately, grey when read only; any other Move to Trash. */
static void
test_trash_rows(
	const char *local_dir)
{
	struct fm_tab *tab;
	char folder[FM_PATH_MAX + 8];
	char path[FM_PATH_MAX + 32];
	unsigned index;
	FILE *file;
	int enabled;

	snprintf(folder, sizeof(folder), "%s/rows", local_dir);
	check("c17_mkdir", mkdir_p(folder) == 0);
	for (index = 0U; index < 2U; index++) {
		snprintf(path, sizeof(path), "%s/r%u", folder, index);
		file = fopen(path, "w");
		check("c17_write", file != NULL && fclose(file) == 0);
	}
	go(folder);
	for (index = 0U; index < 300U && fm_ui_tab(&test_app)->listing.count != 2U; index++)
		pump(20U);
	tab = fm_ui_tab(&test_app);
	check("c17_listing", tab->listing.count == 2U);
	if (tab->listing.count != 2U)
		return;
	writable_servers("\"mounted\":true");

	/* This computer's only. */
	tab = fm_ui_tab(&test_app);
	tab->listing.entries[0].selected = 1;
	tab->listing.entries[1].selected = 1;
	check("c17_local_move", items_row("Move to Trash", &enabled) == 1 && enabled != 0);
	check("c17_local_no_delete", items_row("Delete Immediately", &enabled) == 0);

	/* All on a writable server. */
	for (index = 0U; index < 2U; index++) {
		snprintf(path, sizeof(path), "%s/r%u", open_nas, index);
		free(tab->listing.entries[index].path);
		tab->listing.entries[index].path = strdup(path);
	}
	check("c17_writable_delete", items_row("Delete Immediately", &enabled) == 1 && enabled != 0);
	check("c17_writable_no_move", items_row("Move to Trash", &enabled) == 0);

	/* One of them on a read-only server: grey. */
	snprintf(path, sizeof(path), "%s/r1", open_box);
	free(tab->listing.entries[1].path);
	tab->listing.entries[1].path = strdup(path);
	check("c17_read_only_grey", items_row("Delete Immediately", &enabled) == 1 && enabled == 0);

	/* The mount itself: grey too. */
	free(tab->listing.entries[1].path);
	tab->listing.entries[1].path = strdup(open_nas);
	check("c17_mount_grey", items_row("Delete Immediately", &enabled) == 1 && enabled == 0);

	/* One of this computer among the server's: Move to Trash. */
	snprintf(path, sizeof(path), "%s/r1", folder);
	free(tab->listing.entries[1].path);
	tab->listing.entries[1].path = strdup(path);
	check("c17_mixed_move", items_row("Move to Trash", &enabled) == 1 && enabled != 0);
	check("c17_mixed_no_delete", items_row("Delete Immediately", &enabled) == 0);
}

/*
 * B1 to B5: a row not mounted connects and opens its folder once there, only
 * where it was asked for; a failed one opens Remote Files.
 */
static void
test_open_and_disconnect(
	struct kl_text *text,
	const char *work_dir)
{
	char home_dir[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	char sub_dir[FM_PATH_MAX + 8];
	char doc[FM_PATH_MAX + 16];
	char doc2[FM_PATH_MAX + 16];
	char mounts_json[4096];
	struct fm_location location;
	const struct fm_tab *tab;
	unsigned before;
	unsigned index;
	FILE *out;

	snprintf(home_dir, sizeof(home_dir), "%s/7", work_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	snprintf(sub_dir, sizeof(sub_dir), "%s/Sub", local_dir);
	snprintf(open_nas, sizeof(open_nas), "%s/Servers/nas", home_dir);
	snprintf(open_box, sizeof(open_box), "%s/Servers/box", home_dir);
	snprintf(doc, sizeof(doc), "%s/doc.txt", local_dir);
	snprintf(doc2, sizeof(doc2), "%s/doc2.txt", local_dir);
	check("b_mkdir", mkdir_p(sub_dir) == 0 && mkdir_p(open_nas) == 0 && mkdir_p(open_box) == 0);
	out = fopen(doc, "w");
	check("b_doc", out != NULL);
	if (out != NULL) {
		fputs("kept\n", out);
		fclose(out);
	}
	out = fopen(doc2, "w");
	check("b_doc2", out != NULL);
	if (out != NULL)
		fclose(out);
	set_home(home_dir);
	set_desktop_mount(NULL, NULL);
	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"smb\",\"name\":\"nas\",\"path\":\"%s\",\"mounted\":true},"
		 "{\"account\":\"a2\",\"service\":\"sftp\",\"name\":\"box\",\"path\":\"%s\",\"mounted\":false}]}",
		 open_nas, open_box);
	check("b_srv_start", server_start(home_dir, mounts_json) == 0);
	check("b_app", fm_app_init(&test_app, text, local_dir) == 0);
	wait_server_places(2U);
	check("b_rows", count_server_places() == 2U);
	check("b_status", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);

	/* B1: one press connects; the folder opens once the server is mounted. */
	check("b1_press", press_server("box", FM_BUTTON_LEFT) == 1);
	wait_connects(1U);
	check("b1_connect", connect_calls() == 1U);
	(void)pthread_mutex_lock(&test_server.lock);
	check("b1_connect_id", strstr(test_server.connect_json, "\"a2\"") != NULL);
	(void)pthread_mutex_unlock(&test_server.lock);
	check("b1_not_yet", shows(local_dir));
	check("b1_connecting", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connecting\"", 0) == 1);
	check("b1_still_waiting", shows(local_dir));
	check("b1_mounted", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connected\"", 1) == 1);
	check("b1_opened", shows(open_box));
	check("b1_one_connect", connect_calls() == 1U);

	/* B2: another folder, another tab, or the tab closed: nothing opens. */
	go(local_dir);
	check("b2_off", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	check("b2_press", press_server("box", FM_BUTTON_LEFT) == 1);
	go(sub_dir);
	check("b2_mounted", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connected\"", 1) == 1);
	check("b2_moved_stays", shows(sub_dir));

	go(local_dir);
	check("b2_tab_off", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	check("b2_tab_press", press_server("box", FM_BUTTON_LEFT) == 1);
	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_FOLDER;
	snprintf(location.path, sizeof(location.path), "%s", local_dir);
	fm_tabs_new(&test_app, &location);
	fm_ui_tick(&test_app, (uint64_t)test_now_ms());
	check("b2_tab_mounted", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connected\"", 1) == 1);
	check("b2_other_tab_stays", test_app.tab_count == 2 && shows(local_dir));
	fm_tabs_close(&test_app, test_app.tab_index);
	pump(100U);
	check("b2_first_tab_stays", test_app.tab_count == 1 && shows(local_dir));

	check("b2_close_off", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	fm_tabs_new(&test_app, &location);
	check("b2_close_press", press_server("box", FM_BUTTON_LEFT) == 1);
	fm_tabs_close(&test_app, test_app.tab_index);
	fm_ui_tick(&test_app, (uint64_t)test_now_ms());
	check("b2_close_mounted", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connected\"", 1) == 1);
	check("b2_closed_stays", test_app.tab_count == 1 && shows(local_dir));

	/* A full history moves on without a new step; that is another place too. */
	for (index = 0U; index < FM_HISTORY + 4U; index++)
		go((index % 2U) == 0U ? sub_dir : local_dir);
	check("b2_full_off", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	tab = fm_ui_tab(&test_app);
	check("b2_full", tab->history_index == FM_HISTORY - 1);
	check("b2_full_press", press_server("box", FM_BUTTON_LEFT) == 1);
	go(sub_dir);
	check("b2_full_mounted", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connected\"", 1) == 1);
	check("b2_full_stays", shows(sub_dir));

	/* B3: pressing twice asks once. */
	go(local_dir);
	check("b3_off", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	before = connect_calls();
	check("b3_press", press_server("box", FM_BUTTON_LEFT) == 1 && press_server("box", FM_BUTTON_LEFT) == 1);
	wait_connects(before + 1U);
	check("b3_once", connect_calls() == before + 1U);
	go(sub_dir);
	pump(100U);
	go(local_dir);

	/* B4: a question or a failure while waiting opens Remote Files once. */
	check("b4_off", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	spawn_calls = 0U;
	check("b4_press", press_server("box", FM_BUTTON_LEFT) == 1);
	check("b4_question", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"question\"", 0) == 1);
	check("b4_spawned", spawn_calls == 1U && strcmp(spawn_path, TEST_REMOTEFILES) == 0);
	check("b4_again", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"question\"", 0) == 1);
	check("b4_once", spawn_calls == 1U);
	check("b4_later_mounted", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connected\"", 1) == 1);
	check("b4_not_opened", shows(local_dir));
	check("b4_off_again", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	spawn_calls = 0U;
	check("b4_press_again", press_server("box", FM_BUTTON_LEFT) == 1);
	check("b4_failed", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"failed\"", 0) == 1);
	check("b4_failed_more", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"failed\"", 0) == 1);
	check("b4_failed_once", spawn_calls == 1U);

	/* B5: a failed row asks nothing of the daemon; a connecting one waits. */
	before = connect_calls();
	spawn_calls = 0U;
	check("b5_press", press_server("box", FM_BUTTON_LEFT) == 1);
	pump(300U);
	check("b5_no_connect", connect_calls() == before);
	check("b5_spawned", spawn_calls == 1U);
	check("b5_connecting", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connecting\"", 0) == 1);
	spawn_calls = 0U;
	check("b5_press_connecting", press_server("box", FM_BUTTON_LEFT) == 1);
	pump(300U);
	check("b5_waits", connect_calls() == before && spawn_calls == 0U);
	check("b5_mounted", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connected\"", 1) == 1);
	check("b5_opened", shows(open_box));
	go(local_dir);

	/* A CONNECT the daemon refuses is said, and nothing is waited for. */
	check("b5_error_off", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.connect_error = EIO;
	(void)pthread_mutex_unlock(&test_server.lock);
	test_app.message[0] = '\0';
	before = connect_calls();
	check("b5_error_press", press_server("box", FM_BUTTON_LEFT) == 1);
	wait_connects(before + 1U);
	check("b5_error_said", message_is("It could not be done: Input/output error"));
	check("b5_error_mounted", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connected\"", 1) == 1);
	check("b5_error_not_opened", shows(local_dir));
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.connect_error = 0;
	(void)pthread_mutex_unlock(&test_server.lock);

	test_disconnect();
	test_unsent();
	test_rows_and_drop(local_dir);
	test_move_to(local_dir);
	test_trash_rows(local_dir);

	server_stop();
	fm_app_release(&test_app);
}

/* B6: the eject button and the menu disconnect, asking; what is left open or refused is said. */
static void
test_disconnect(void)
{
	char reply[64];
	unsigned action;
	unsigned before;
	int enabled;

	check("b6_status", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	before = disconnect_calls();
	check("b6_eject", press_eject("nas") == 1);
	wait_disconnects(before + 1U);
	check("b6_sent", disconnect_calls() == before + 1U);
	check("b6_ask", disconnect_json_has("\"ask\"") && disconnect_json_has("\"a1\""));
	check("b6_no_box_eject", press_eject("box") == 0);

	server_disconnect_reply("{\"busy\":2,\"pending\":0}");
	test_app.message[0] = '\0';
	check("b6_menu", menu_row("nas", "Disconnect", &action, &enabled) == 1 && enabled != 0);
	(void)fm_ui_context_action(&test_app, action);
	wait_disconnects(before + 2U);
	check("b6_menu_sent", disconnect_calls() == before + 2U);
	check("b6_busy_said", message_is("Files on this server are open. Close them first."));

	server_disconnect_reply("{\"error\":5}");
	test_app.message[0] = '\0';
	check("b6_eject_error", press_eject("nas") == 1);
	wait_disconnects(before + 3U);
	check("b6_error_said", message_is("It could not be done: Input/output error"));

	snprintf(reply, sizeof(reply), "{\"error\":%d}", ECANCELED);
	server_disconnect_reply(reply);
	test_app.message[0] = '\0';
	check("b6_eject_canceled", press_eject("nas") == 1);
	wait_disconnects(before + 4U);
	check("b6_canceled_quiet", test_app.message[0] == '\0');

	snprintf(reply, sizeof(reply), "{\"error\":%d}", EALREADY);
	server_disconnect_reply(reply);
	check("b6_eject_already", press_eject("nas") == 1);
	wait_disconnects(before + 5U);
	check("b6_already_quiet", test_app.message[0] == '\0');
	server_disconnect_reply("{\"busy\":0,\"pending\":0}");
}

/* Changes not sent or blocked are left to Remote Files' window: nothing is disconnected for them. */
static void
test_unsent(void)
{
	unsigned before;

	check("c_pending", two_servers("\"phase\":\"connected\",\"pending\":1", 1, "\"phase\":\"off\"", 0) == 1);
	before = disconnect_calls();
	spawn_calls = 0U;
	check("c_pending_eject", press_eject("nas") == 1);
	pump(500U);
	check("c_pending_not_sent", disconnect_calls() == before);
	check("c_pending_window", spawn_calls == 1U && strcmp(spawn_path, TEST_REMOTEFILES) == 0);

	check("c_blocked", two_servers("\"phase\":\"connected\",\"blocked\":1", 1, "\"phase\":\"off\"", 0) == 1);
	spawn_calls = 0U;
	check("c_blocked_eject", press_eject("nas") == 1);
	pump(500U);
	check("c_blocked_not_sent", disconnect_calls() == before);
	check("c_blocked_window", spawn_calls == 1U);

	check("c_reply", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	server_disconnect_reply("{\"busy\":0,\"pending\":3}");
	spawn_calls = 0U;
	test_app.message[0] = '\0';
	check("c_reply_eject", press_eject("nas") == 1);
	wait_disconnects(before + 1U);
	check("c_reply_sent", disconnect_calls() == before + 1U);
	check("c_reply_window", spawn_calls == 1U);
	check("c_reply_quiet", test_app.message[0] == '\0');
	server_disconnect_reply("{\"busy\":0,\"pending\":0}");
}

/* B7 and B8: the rows of a right click, and nothing dropped on a server that is not mounted. */
static void
test_rows_and_drop(
	const char *local_dir)
{
	struct fm_context context;
	struct stat status;
	char doc[FM_PATH_MAX + 16];
	char doc2[FM_PATH_MAX + 16];
	char copied[FM_PATH_MAX + 16];
	unsigned action;
	unsigned index;
	unsigned before;
	int enabled;
	int shown_box;
	int tabs;

	snprintf(doc, sizeof(doc), "%s/doc.txt", local_dir);
	snprintf(doc2, sizeof(doc2), "%s/doc2.txt", local_dir);
	snprintf(copied, sizeof(copied), "%s/doc2.txt", open_nas);
	go(local_dir);
	check("b7_status", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);

	/* A mounted server's rows. */
	check("b7_nas_tab", menu_row("nas", "Open in New Tab", &action, &enabled) == 1 && enabled != 0);
	check("b7_nas_disconnect", menu_row("nas", "Disconnect", &action, &enabled) == 1 && enabled != 0);
	check("b7_nas_settings", menu_row("nas", "Server Settings...", &action, &enabled) == 1 && enabled != 0);
	check("b7_nas_no_connect", menu_row("nas", "Connect", &action, &enabled) == 0);
	spawn_calls = 0U;
	check("b7_settings_row", menu_row("nas", "Server Settings...", &action, &enabled) == 1);
	(void)fm_ui_context_action(&test_app, action);
	check("b7_settings_window", spawn_calls == 1U && strcmp(spawn_path, TEST_REMOTEFILES) == 0);

	/* A server that is off. */
	check("b7_box_tab_grey", menu_row("box", "Open in New Tab", &action, &enabled) == 1 && enabled == 0);
	check("b7_box_no_disconnect", menu_row("box", "Disconnect", &action, &enabled) == 0);
	check("b7_box_connect", menu_row("box", "Connect", &action, &enabled) == 1 && enabled != 0);
	before = connect_calls();
	(void)fm_ui_context_action(&test_app, action);
	wait_connects(before + 1U);
	check("b7_connect_sent", connect_calls() == before + 1U);
	check("b7_connect_mounted", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"connected\"", 1) == 1);
	check("b7_connect_opens_nothing", shows(local_dir));
	check("b7_failed", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"failed\"", 0) == 1);
	check("b7_failed_disconnect", menu_row("box", "Disconnect", &action, &enabled) == 1 && enabled != 0);

	/* A middle click on a row not mounted does nothing. */
	tabs = test_app.tab_count;
	before = connect_calls();
	spawn_calls = 0U;
	check("b7_middle", press_server("box", FM_BUTTON_MIDDLE) == 1);
	pump(300U);
	check("b7_middle_nothing", test_app.tab_count == tabs && connect_calls() == before && spawn_calls == 0U);

	/* B8: a file dropped on a row not mounted stays where it is. */
	go(local_dir);
	check("b8_off", two_servers("\"phase\":\"connected\"", 1, "\"phase\":\"off\"", 0) == 1);
	for (index = 0U; index < 300U && fm_ui_tab(&test_app)->listing.count < 3U; index++)
		pump(20U);
	check("b8_drag", drag_to_server("doc.txt", "box") == 1);
	check("b8_no_task", test_app.task_count == 0);
	check("b8_file_kept", stat(doc, &status) == 0 && status.st_size == 5);

	/* The same drag onto a mounted server copies the file (another file system), so the check above means something. */
	check("b8_control_drag", drag_to_server("doc2.txt", "nas") == 1);
	for (index = 0U; index < 300U && stat(copied, &status) != 0; index++)
		pump(20U);
	check("b8_control_copied", stat(copied, &status) == 0 && stat(doc2, &status) == 0);

	/* A server not mounted is no destination of Move To either. */
	draw_frame();
	shown_box = 0;
	press_at(0, 0, FM_BUTTON_LEFT);
	memset(&context, 0, sizeof(context));
	test_app.context_where = FM_CONTEXT_ITEMS;
	fm_select_only(fm_ui_tab(&test_app), 0);
	fm_ui_context(&test_app, &context);
	for (index = 0U; index < context.count; index++) {
		if (strcmp(context.rows[index].label, "box") == 0)
			shown_box = 1;
	}
	check("b8_move_to_rows", context.count != 0U && shown_box == 0);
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
int kl_launch(struct kl_app *a, const struct kl_launch_options *o) { UNUSED_PARAMETER(a); spawn_calls++; snprintf(spawn_path, sizeof(spawn_path), "%s", o->argv[0]); return 0; }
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
	test_open_and_disconnect(&text, argv[3]);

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
