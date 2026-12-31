/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Files' removal of the files of the servers of Remote Files:
 * a server's item is asked about and deleted for good, a read-only one is
 * refused, anything the daemon has not told of goes to the trash of this
 * computer, and no removal goes into a mount.
 *
 *   files-server-delete-test FONT FALLBACK WORKDIR
 *
 * Each case has a folder of its own under WORKDIR, a home with the mounts in
 * it; the mounts are ordinary folders, which the wrapped stat, lstat and
 * fstat give a device of their own where a case needs one.  Nothing is
 * removed by the test itself.
 */

#include "files.h"
#include "mounts.h"
#include "ops.h"
#include "userland/desktop/libkeiland/settings-private.h"
#include "userland/desktop/preview/client.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Suppresses unused parameter warnings in host stubs. */
#define UNUSED_PARAMETER(name) ((void)(name))

/* The window's frame. */
#define TEST_WIDTH		1120
#define TEST_HEIGHT		720

/* The deepest folder of the ordinary tree. */
#define TEST_DEPTH		40

/* A host settings stub instance. */
struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
	uint32_t next_request;
};

/* How many checks ran and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The window under test. */
static struct fm_app test_app;

/* The programs started: how many, and the last one's path. */
static unsigned spawn_calls;
static char spawn_path[256];

/* The folders of the case that runs. */
static char test_home[FM_PATH_MAX];
static char test_local[FM_PATH_MAX];
static char test_servers[FM_PATH_MAX];
static char test_cloud[FM_PATH_MAX];

/* The folder that has a device of its own, empty for none. */
static char test_volume[FM_PATH_MAX];

/* The paths the cloud's trash was given, and their count. */
static char test_cloud_given[FM_PATH_MAX];
static unsigned test_cloud_count;

/* The allocation that fails: how many are let through first, -1 when none fails. */
static int test_fail_after = -1;

/* Link-time --wrap targets of the C library. */
int __real_stat(const char *path, struct stat *status);
int __real_lstat(const char *path, struct stat *status);
int __real_fstat(int descriptor, struct stat *status);
char *__real_strdup(const char *text);
void *__real_calloc(size_t count, size_t size);
int __wrap_stat(const char *path, struct stat *status);
int __wrap_lstat(const char *path, struct stat *status);
int __wrap_fstat(int descriptor, struct stat *status);
char *__wrap_strdup(const char *text);
void *__wrap_calloc(size_t count, size_t size);

static void check(const char *name, int cond);
static int64_t test_now_ms(void);
static void sleep_ms(unsigned ms);
static int in_volume(const char *path);
static int allocation_fails(void);
static void mkdir_p(const char *path);
static void write_file(const char *path, const char *text);
static int exists(const char *path);
static int content_is(const char *path, const char *text);
static int message_has(const char *part);
static void servers_told(int count, const struct fm_mounts_server *servers);
static void begin(struct kl_text *text, const char *work_dir, const char *name);
static void end(void);
static void go(const char *path, size_t items);
static void select_named(const char *const *names, size_t count);
static void select_paths(const char *const *paths, size_t count);
static void run_tasks(void);
static int trashed(const char *name, const char *text);
static int cloud_inside_stub(const struct fm_app *app, const char *path);
static int cloud_trash_stub(struct fm_app *app, char *const *paths, size_t count);
static void join(char *out, const char *folder, const char *name);
static void test_without_answers(struct kl_text *text, const char *work_dir);
static void test_ask_and_delete(struct kl_text *text, const char *work_dir);
static void test_read_only(struct kl_text *text, const char *work_dir);
static void test_doubt(struct kl_text *text, const char *work_dir);
static void test_mixed(struct kl_text *text, const char *work_dir);
static void test_changed_while_asked(struct kl_text *text, const char *work_dir);
static void test_mount_itself(struct kl_text *text, const char *work_dir);
static void test_links(struct kl_text *text, const char *work_dir);
static void test_boundary(struct kl_text *text, const char *work_dir);
static void test_failure_midway(struct kl_text *text, const char *work_dir);
static void test_drop_on_trash(struct kl_text *text, const char *work_dir);
static void test_no_memory(struct kl_text *text, const char *work_dir);

/* Gives a path inside the volume its own device. */
int
__wrap_stat(
	const char *path,
	struct stat *status)
{
	int result;

	result = __real_stat(path, status);
	if (result == 0 && in_volume(path))
		status->st_dev ^= (dev_t)0x10000U;
	return result;
}

/* Gives a path inside the volume its own device. */
int
__wrap_lstat(
	const char *path,
	struct stat *status)
{
	int result;

	result = __real_lstat(path, status);
	if (result == 0 && in_volume(path))
		status->st_dev ^= (dev_t)0x10000U;
	return result;
}

/* Gives an open folder inside the volume its own device. */
int
__wrap_fstat(
	int descriptor,
	struct stat *status)
{
	char link[64];
	char path[FM_PATH_MAX];
	ssize_t length;
	int result;

	result = __real_fstat(descriptor, status);
	if (result != 0 || test_volume[0] == '\0')
		return result;
	snprintf(link, sizeof(link), "/proc/self/fd/%d", descriptor);
	length = readlink(link, path, sizeof(path) - 1U);
	if (length <= 0)
		return result;
	path[length] = '\0';
	if (in_volume(path))
		status->st_dev ^= (dev_t)0x10000U;
	return result;
}

/* Fails the chosen allocation. */
char *
__wrap_strdup(
	const char *text)
{
	if (allocation_fails())
		return NULL;
	return __real_strdup(text);
}

/* Fails the chosen allocation. */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	if (allocation_fails())
		return NULL;
	return __real_calloc(count, size);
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

/* Tells whether a path is the volume or below it. */
static int
in_volume(
	const char *path)
{
	size_t length;

	length = strlen(test_volume);
	if (length == 0U || path == NULL || strncmp(path, test_volume, length) != 0)
		return 0;
	return path[length] == '/' || path[length] == '\0';
}

/* Tells whether this allocation is the one that fails. */
static int
allocation_fails(void)
{
	if (test_fail_after < 0)
		return 0;
	if (test_fail_after == 0) {
		test_fail_after = -1;
		return 1;
	}
	test_fail_after--;
	return 0;
}

/* Makes a folder and those above it. */
static void
mkdir_p(
	const char *path)
{
	char copy[FM_PATH_MAX];
	char *slash;

	snprintf(copy, sizeof(copy), "%s", path);
	for (slash = strchr(copy + 1, '/'); slash != NULL; slash = strchr(slash + 1, '/')) {
		*slash = '\0';
		(void)mkdir(copy, 0700);
		*slash = '/';
	}
	(void)mkdir(copy, 0700);
}

/* Writes a new file. */
static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL) {
		check("write_file", 0);
		return;
	}
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Tells whether a name is there (a link too). */
static int
exists(
	const char *path)
{
	struct stat status;

	return __real_lstat(path, &status) == 0;
}

/* Tells whether a file holds a text. */
static int
content_is(
	const char *path,
	const char *text)
{
	char content[256];
	size_t length;
	FILE *file;

	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	length = fread(content, 1U, sizeof(content) - 1U, file);
	content[length] = '\0';
	(void)fclose(file);
	return strcmp(content, text) == 0;
}

/* Tells whether the status pill says a part of a text. */
static int
message_has(
	const char *part)
{
	return strstr(test_app.message, part) != NULL;
}

/* Tells the table of mounts the desktop's answer and the servers. */
static void
servers_told(
	int count,
	const struct fm_mounts_server *servers)
{
	struct kl_machine_mount mount;

	/* The desktop's answer too, without which nothing is judged a server's. */
	memset(&mount, 0, sizeof(mount));
	snprintf(mount.path, sizeof(mount.path), "/");
	snprintf(mount.type, sizeof(mount.type), "ufs");
	fm_mounts_set(&mount, 1U);
	fm_mounts_set_servers(servers, (size_t)count);
}

/* Makes the folders of a case and a window in its home. */
static void
begin(
	struct kl_text *text,
	const char *work_dir,
	const char *name)
{
	char path[FM_PATH_MAX];

	snprintf(test_home, sizeof(test_home), "%s/%s", work_dir, name);
	join(test_local, test_home, "Local");
	join(test_servers, test_home, "Servers");
	join(test_cloud, test_home, "Cloud");
	mkdir_p(test_local);
	join(path, test_servers, "nas");
	mkdir_p(path);
	join(path, test_servers, "ro");
	mkdir_p(path);
	join(path, test_servers, "box");
	mkdir_p(path);
	join(path, test_servers, "nas2");
	mkdir_p(path);
	join(path, test_cloud, "OneDrive");
	mkdir_p(path);
	setenv("HOME", test_home, 1);
	setenv("XDG_CONFIG_HOME", test_home, 1);
	setenv("XDG_CACHE_HOME", test_home, 1);
	setenv("XDG_DATA_HOME", test_home, 1);
	test_volume[0] = '\0';
	test_cloud_given[0] = '\0';
	test_cloud_count = 0U;
	if (fm_app_init(&test_app, text, test_local) != 0) {
		check("app_init", 0);
		exit(2);
	}
	test_app.cloud_inside = cloud_inside_stub;
	test_app.cloud_trash = cloud_trash_stub;
}

/* Lets the case's window and the servers go. */
static void
end(void)
{
	run_tasks();
	test_volume[0] = '\0';
	fm_mounts_set_servers(NULL, 0U);
	fm_app_release(&test_app);
}

/* Goes to a folder and waits for its listing to have the items. */
static void
go(
	const char *path,
	size_t items)
{
	struct fm_location location;
	int64_t deadline;

	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_FOLDER;
	snprintf(location.path, sizeof(location.path), "%s", path);
	fm_ui_go(&test_app, &location);
	deadline = test_now_ms() + 15000;
	while (fm_ui_tab(&test_app)->listing.count != items && test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		sleep_ms(10U);
	}
	check("go_listing", fm_ui_tab(&test_app)->listing.count == items);
}

/* Selects the items of the listing shown with these names. */
static void
select_named(
	const char *const *names,
	size_t count)
{
	struct fm_tab *tab;
	size_t index;
	size_t name;
	size_t found;

	tab = fm_ui_tab(&test_app);
	found = 0U;
	for (index = 0U; index < tab->listing.count; index++) {
		tab->listing.entries[index].selected = 0;
		for (name = 0U; name < count; name++) {
			if (strcmp(tab->listing.entries[index].name, names[name]) != 0)
				continue;
			tab->listing.entries[index].selected = 1;
			tab->cursor = (int)index;
			found++;
		}
	}
	check("select_named", found == count);
}

/*
 * Selects paths from several folders, as Recents and a search show them: the
 * first items of the folder shown are given these paths.
 */
static void
select_paths(
	const char *const *paths,
	size_t count)
{
	struct fm_tab *tab;
	size_t index;

	tab = fm_ui_tab(&test_app);
	check("select_paths", tab->listing.count >= count);
	for (index = 0U; index < tab->listing.count; index++) {
		tab->listing.entries[index].selected = 0;
		if (index >= count)
			continue;
		free(tab->listing.entries[index].path);
		tab->listing.entries[index].path = strdup(paths[index]);
		tab->listing.entries[index].selected = 1;
	}
}

/* Runs the window until its tasks are done. */
static void
run_tasks(void)
{
	int64_t deadline;

	deadline = test_now_ms() + 30000;
	do {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (test_app.task_count == 0)
			break;
		sleep_ms(10U);
	} while (test_now_ms() < deadline);
	check("tasks_done", test_app.task_count == 0);
}

/* Tells whether this computer's trash holds a file of a name with a text. */
static int
trashed(
	const char *name,
	const char *text)
{
	char path[FM_PATH_MAX + 256];

	snprintf(path, sizeof(path), "%s/Trash/files/%s", test_home, name);
	return content_is(path, text);
}

/* The cloud's answer: what is under Cloud. */
static int
cloud_inside_stub(
	const struct fm_app *app,
	const char *path)
{
	size_t length;

	UNUSED_PARAMETER(app);
	length = strlen(test_cloud);
	return strncmp(path, test_cloud, length) == 0 && path[length] == '/';
}

/* Records what the cloud's trash is given. */
static int
cloud_trash_stub(
	struct fm_app *app,
	char *const *paths,
	size_t count)
{
	UNUSED_PARAMETER(app);
	test_cloud_count += (unsigned)count;
	snprintf(test_cloud_given, sizeof(test_cloud_given), "%s", paths[0]);
	return 0;
}

/* Puts a folder and a name together. */
static void
join(
	char *out,
	const char *folder,
	const char *name)
{
	snprintf(out, FM_PATH_MAX, "%s/%s", folder, name);
}

/*
 * C4, the first part: before any answer of the desktop, and with no server
 * told, nothing is a server's and Delete takes it to the trash.  It runs
 * first, as the desktop's answer stays once given.
 */
static void
test_without_answers(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const names[] = { "a.txt" };
	char folder[FM_PATH_MAX];
	char file[FM_PATH_MAX];

	begin(text, work_dir, "c4a");
	join(folder, test_servers, "nas");
	join(file, folder, "a.txt");
	write_file(file, "a");
	go(folder, 1U);
	select_named(names, 1U);
	fm_action_trash(&test_app);
	check("c4_no_answer_dialog", test_app.dialog == FM_DIALOG_NONE);
	run_tasks();
	check("c4_no_answer_gone", !exists(file));
	check("c4_no_answer_trash", trashed("a.txt", "a"));
	end();
}

/* C1 and C2: a writable server's file is asked about, and deleted only on yes. */
static void
test_ask_and_delete(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const names[] = { "a.txt" };
	struct fm_mounts_server servers[1];
	char folder[FM_PATH_MAX];
	char file[FM_PATH_MAX];
	char trash[FM_PATH_MAX];
	int undo;

	begin(text, work_dir, "c1");
	join(folder, test_servers, "nas");
	join(file, folder, "a.txt");
	join(trash, test_home, "Trash/files/a.txt");
	servers[0].path = folder;
	servers[0].writable = 1;
	servers_told(1, servers);
	write_file(file, "a");
	go(folder, 1U);
	select_named(names, 1U);

	/* Cancel first. */
	fm_action_trash(&test_app);
	check("c2_dialog", test_app.dialog == FM_DIALOG_DELETE_SERVER);
	check("c2_there", exists(file));
	fm_action_confirm(&test_app, 0);
	run_tasks();
	check("c2_kept", exists(file) && test_app.task_count == 0 && test_app.dialog == FM_DIALOG_NONE);

	/* Then Delete. */
	select_named(names, 1U);
	undo = test_app.undo.undo_count;
	fm_action_trash(&test_app);
	check("c1_dialog", test_app.dialog == FM_DIALOG_DELETE_SERVER && test_app.dialog_count == 1U);
	check("c1_there", exists(file));
	fm_action_confirm(&test_app, 1);
	run_tasks();
	check("c1_gone", !exists(file));
	check("c1_no_trash", !exists(trash));
	check("c1_no_undo", test_app.undo.undo_count == undo);
	end();
}

/* C3: a read-only server's file is refused by Delete and by Shift+Delete. */
static void
test_read_only(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const names[] = { "a.txt" };
	struct fm_mounts_server servers[1];
	char folder[FM_PATH_MAX];
	char file[FM_PATH_MAX];

	begin(text, work_dir, "c3");
	join(folder, test_servers, "ro");
	join(file, folder, "a.txt");
	servers[0].path = folder;
	servers[0].writable = 0;
	servers_told(1, servers);
	write_file(file, "a");
	go(folder, 1U);
	select_named(names, 1U);

	test_app.message[0] = '\0';
	fm_action_trash(&test_app);
	check("c3_trash_refused", test_app.dialog == FM_DIALOG_NONE && test_app.task_count == 0);
	check("c3_trash_message", message_has("Read-only file system"));

	test_app.message[0] = '\0';
	fm_action_delete(&test_app);
	check("c3_delete_refused", test_app.dialog == FM_DIALOG_NONE && test_app.task_count == 0);
	check("c3_delete_message", message_has("Read-only file system"));
	run_tasks();
	check("c3_kept", content_is(file, "a"));
	end();
}

/* C4: what cannot be judged goes the way of the trash of this computer. */
static void
test_doubt(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const names[] = { "a.txt" };
	static const char *const cases[] = { "empty", "nas2", "dots" };
	struct fm_mounts_server servers[1];
	char folder[FM_PATH_MAX];
	char nas[FM_PATH_MAX];
	char file[FM_PATH_MAX];
	char dotted[FM_PATH_MAX + 32];
	char name[64];
	const char *path[1];
	size_t index;

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(name, sizeof(name), "c4-%s", cases[index]);
		begin(text, work_dir, name);
		join(nas, test_servers, "nas");
		join(folder, test_servers, strcmp(cases[index], "nas2") == 0 ? "nas2" : "nas");
		join(file, folder, "a.txt");
		write_file(file, "a");
		servers[0].path = nas;
		servers[0].writable = 1;
		if (strcmp(cases[index], "empty") != 0)
			servers_told(1, servers);
		go(folder, 1U);
		if (strcmp(cases[index], "dots") == 0) {
			snprintf(dotted, sizeof(dotted), "%s/../nas/a.txt", nas);
			path[0] = dotted;
			select_paths(path, 1U);
		} else {
			select_named(names, 1U);
		}
		fm_action_trash(&test_app);
		check(name, test_app.dialog == FM_DIALOG_NONE && test_app.task_count == 1 && test_app.tasks[0]->kind == FM_TASK_TRASH);
		run_tasks();
		check("c4_gone", !exists(file));
		check("c4_trashed", trashed("a.txt", "a"));
		end();
	}
}

/* C5: a mixed selection goes each its own way, and only the server's is asked about. */
static void
test_mixed(
	struct kl_text *text,
	const char *work_dir)
{
	struct fm_mounts_server servers[1];
	char nas[FM_PATH_MAX];
	char local[FM_PATH_MAX];
	char served[FM_PATH_MAX];
	char cloud[FM_PATH_MAX];
	char filler[FM_PATH_MAX];
	const char *paths[3];
	char name[32];
	unsigned index;

	begin(text, work_dir, "c5");
	join(nas, test_servers, "nas");
	join(local, test_local, "local.txt");
	join(served, nas, "served.txt");
	join(cloud, test_cloud, "OneDrive/cloud.txt");
	write_file(local, "local");
	write_file(served, "served");
	write_file(cloud, "cloud");
	for (index = 0U; index < 2U; index++) {
		snprintf(name, sizeof(name), "filler%u", index);
		join(filler, test_local, name);
		write_file(filler, "f");
	}
	servers[0].path = nas;
	servers[0].writable = 1;
	servers_told(1, servers);
	go(test_local, 3U);
	paths[0] = local;
	paths[1] = served;
	paths[2] = cloud;
	select_paths(paths, 3U);

	fm_action_trash(&test_app);
	check("c5_dialog", test_app.dialog == FM_DIALOG_DELETE_SERVER && test_app.dialog_count == 1U &&
	    strcmp(test_app.dialog_paths[0], served) == 0);
	check("c5_cloud_given", test_cloud_count == 1U && strcmp(test_cloud_given, cloud) == 0);
	run_tasks();
	check("c5_local_trashed", !exists(local) && trashed("local.txt", "local"));
	fm_action_confirm(&test_app, 1);
	run_tasks();
	check("c5_served_gone", !exists(served));
	check("c5_local_still", trashed("local.txt", "local"));
	check("c5_cloud_kept", exists(cloud));
	end();
}

/* C6 and C7: a server gone or turned read-only while asked about: nothing is deleted. */
static void
test_changed_while_asked(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const names[] = { "a.txt", "b.txt" };
	struct fm_mounts_server servers[2];
	char nas[FM_PATH_MAX];
	char box[FM_PATH_MAX];
	char a[FM_PATH_MAX];
	char b[FM_PATH_MAX];
	char filler[FM_PATH_MAX];
	const char *paths[2];
	unsigned one;

	/* C6: the table forgets the servers. */
	begin(text, work_dir, "c6");
	join(nas, test_servers, "nas");
	join(a, nas, "a.txt");
	join(b, nas, "b.txt");
	write_file(a, "a");
	write_file(b, "b");
	servers[0].path = nas;
	servers[0].writable = 1;
	servers_told(1, servers);
	go(nas, 2U);
	select_named(names, 2U);
	fm_action_trash(&test_app);
	check("c6_dialog", test_app.dialog == FM_DIALOG_DELETE_SERVER);
	fm_mounts_set_servers(NULL, 0U);
	test_app.message[0] = '\0';
	fm_action_confirm(&test_app, 1);
	check("c6_no_task", test_app.task_count == 0 && test_app.dialog == FM_DIALOG_NONE);
	check("c6_message", message_has("Input/output error"));
	run_tasks();
	check("c6_kept", content_is(a, "a") && content_is(b, "b"));
	end();

	/* C7: read-only now, both or only one of the two. */
	for (one = 0U; one < 2U; one++) {
		begin(text, work_dir, one != 0U ? "c7-one" : "c7-all");
		join(nas, test_servers, "nas");
		join(box, test_servers, "box");
		join(a, nas, "a.txt");
		join(b, box, "b.txt");
		write_file(a, "a");
		write_file(b, "b");
		join(filler, test_local, "x");
		write_file(filler, "x");
		join(filler, test_local, "y");
		write_file(filler, "y");
		servers[0].path = nas;
		servers[0].writable = 1;
		servers[1].path = box;
		servers[1].writable = 1;
		servers_told(2, servers);
		go(test_local, 2U);
		paths[0] = a;
		paths[1] = b;
		select_paths(paths, 2U);
		fm_action_trash(&test_app);
		check("c7_dialog", test_app.dialog == FM_DIALOG_DELETE_SERVER && test_app.dialog_count == 2U);
		servers[0].writable = one != 0U ? 1 : 0;
		servers[1].writable = 0;
		servers_told(2, servers);
		test_app.message[0] = '\0';
		fm_action_confirm(&test_app, 1);
		check("c7_no_task", test_app.task_count == 0);
		check("c7_message", message_has("Read-only file system"));
		run_tasks();
		check("c7_kept", content_is(a, "a") && content_is(b, "b"));
		end();
	}
}

/* C8: the mount itself is refused by Delete and Shift+Delete. */
static void
test_mount_itself(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const names[] = { "nas" };
	struct fm_mounts_server servers[1];
	char nas[FM_PATH_MAX];
	char file[FM_PATH_MAX];

	begin(text, work_dir, "c8");
	join(nas, test_servers, "nas");
	join(file, nas, "a.txt");
	write_file(file, "a");
	servers[0].path = nas;
	servers[0].writable = 1;
	servers_told(1, servers);
	go(test_servers, 4U);
	select_named(names, 1U);

	test_app.message[0] = '\0';
	fm_action_trash(&test_app);
	check("c8_trash_refused", test_app.dialog == FM_DIALOG_NONE && test_app.task_count == 0);
	check("c8_trash_message", message_has("Device or resource busy"));
	test_app.message[0] = '\0';
	fm_action_delete(&test_app);
	check("c8_delete_refused", test_app.dialog == FM_DIALOG_NONE && test_app.task_count == 0);
	check("c8_delete_message", message_has("Device or resource busy"));
	run_tasks();
	check("c8_kept", content_is(file, "a"));
	end();
}

/* C9 and C13: a link goes alone, and what it points to stays. */
static void
test_links(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const folder_name[] = { "folder" };
	static const char *const link_name[] = { "link" };
	struct fm_mounts_server servers[1];
	char nas[FM_PATH_MAX];
	char folder[FM_PATH_MAX];
	char outside[FM_PATH_MAX];
	char kept[FM_PATH_MAX];
	char up[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	char served[FM_PATH_MAX];

	/* C9: a server's folder with links out of it. */
	begin(text, work_dir, "c9");
	join(nas, test_servers, "nas");
	join(folder, nas, "folder");
	join(outside, test_local, "outside");
	mkdir_p(folder);
	mkdir_p(outside);
	join(kept, outside, "kept.txt");
	write_file(kept, "kept");
	join(path, folder, "to-folder");
	check("c9_link_folder", symlink(outside, path) == 0);
	join(path, folder, "to-file");
	check("c9_link_file", symlink(kept, path) == 0);
	join(path, folder, "broken");
	check("c9_link_broken", symlink("/nowhere-at-all", path) == 0);
	join(path, folder, "up");
	check("c9_link_up", symlink("..", path) == 0);
	join(up, nas, "beside.txt");
	write_file(up, "beside");
	servers[0].path = nas;
	servers[0].writable = 1;
	servers_told(1, servers);
	go(nas, 2U);
	select_named(folder_name, 1U);
	fm_action_trash(&test_app);
	check("c9_dialog", test_app.dialog == FM_DIALOG_DELETE_SERVER);
	fm_action_confirm(&test_app, 1);
	run_tasks();
	check("c9_folder_gone", !exists(folder));
	check("c9_targets_kept", content_is(kept, "kept") && content_is(up, "beside"));
	end();

	/* C13: a local link to a folder of a server goes to the trash, and the folder stays. */
	begin(text, work_dir, "c13");
	join(nas, test_servers, "nas");
	join(folder, nas, "deep");
	mkdir_p(folder);
	join(served, folder, "a.txt");
	write_file(served, "a");
	join(path, test_local, "link");
	check("c13_link", symlink(folder, path) == 0);
	servers[0].path = nas;
	servers[0].writable = 1;
	servers_told(1, servers);
	go(test_local, 1U);
	select_named(link_name, 1U);
	fm_action_trash(&test_app);
	check("c13_no_dialog", test_app.dialog == FM_DIALOG_NONE);
	run_tasks();
	check("c13_link_gone", !exists(path));
	check("c13_served_kept", content_is(served, "a"));
	end();
}

/* C10 to C12: a delete task never goes into a mount, and an ordinary tree goes whole. */
static void
test_boundary(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const servers_name[] = { "Servers" };
	static const char *const nas_name[] = { "nas" };
	static const char *const tree_name[] = { "tree" };
	char nas[FM_PATH_MAX];
	char file[FM_PATH_MAX];
	char inner[FM_PATH_MAX];
	char tree[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	char deeper[FM_PATH_MAX];
	int level;

	/* C10: a local folder holding a mount, nothing told of the servers. */
	begin(text, work_dir, "c10");
	join(nas, test_servers, "nas");
	join(file, nas, "a.txt");
	write_file(file, "a");
	join(inner, nas, "inner");
	mkdir_p(inner);
	join(path, inner, "b.txt");
	write_file(path, "b");
	snprintf(test_volume, sizeof(test_volume), "%s", nas);
	go(test_home, 4U);
	select_named(servers_name, 1U);
	test_app.message[0] = '\0';
	fm_action_delete(&test_app);
	check("c10_dialog", test_app.dialog == FM_DIALOG_DELETE);
	fm_action_confirm(&test_app, 1);
	run_tasks();
	check("c10_files_kept", content_is(file, "a") && content_is(path, "b"));
	check("c10_folders_kept", exists(nas) && exists(test_servers));
	check("c10_mount_told", message_has("\"nas\" is on another disk and was not deleted."));
	end();

	/* C11: the mount itself as the source. */
	begin(text, work_dir, "c11");
	join(nas, test_servers, "nas");
	join(file, nas, "a.txt");
	write_file(file, "a");
	snprintf(test_volume, sizeof(test_volume), "%s", nas);
	go(test_servers, 4U);
	select_named(nas_name, 1U);
	test_app.message[0] = '\0';
	fm_action_delete(&test_app);
	check("c11_dialog", test_app.dialog == FM_DIALOG_DELETE);
	fm_action_confirm(&test_app, 1);
	run_tasks();
	check("c11_kept", content_is(file, "a") && exists(nas));
	check("c11_mount_told", message_has("\"nas\" is on another disk and was not deleted."));
	end();

	/* C12: an empty folder, a hidden file and a deep tree go whole. */
	begin(text, work_dir, "c12");
	join(tree, test_local, "tree");
	mkdir_p(tree);
	join(path, tree, "empty");
	mkdir_p(path);
	join(path, tree, ".hidden");
	write_file(path, "h");
	snprintf(deeper, sizeof(deeper), "%s", tree);
	for (level = 0; level < TEST_DEPTH; level++) {
		join(path, deeper, "d");
		snprintf(deeper, sizeof(deeper), "%s", path);
		mkdir_p(deeper);
	}
	join(path, deeper, "leaf");
	write_file(path, "l");
	go(test_local, 1U);
	select_named(tree_name, 1U);
	fm_action_delete(&test_app);
	fm_action_confirm(&test_app, 1);
	run_tasks();
	check("c12_gone", !exists(tree));
	end();
}

/* C14: an item that cannot be removed stays with the folders above it, and the rest go. */
static void
test_failure_midway(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const folder_name[] = { "folder" };
	struct fm_mounts_server servers[1];
	char nas[FM_PATH_MAX];
	char folder[FM_PATH_MAX];
	char locked[FM_PATH_MAX];
	char stuck[FM_PATH_MAX];
	char other[FM_PATH_MAX];

	begin(text, work_dir, "c14");
	join(nas, test_servers, "nas");
	join(folder, nas, "folder");
	join(locked, folder, "locked");
	mkdir_p(locked);
	join(stuck, locked, "stuck.txt");
	write_file(stuck, "s");
	join(other, folder, "other.txt");
	write_file(other, "o");
	check("c14_lock", chmod(locked, 0500) == 0);
	servers[0].path = nas;
	servers[0].writable = 1;
	servers_told(1, servers);
	go(nas, 1U);
	select_named(folder_name, 1U);
	test_app.message[0] = '\0';
	fm_action_trash(&test_app);
	fm_action_confirm(&test_app, 1);
	run_tasks();
	check("c14_stuck_kept", content_is(stuck, "s"));
	check("c14_folders_kept", exists(locked) && exists(folder));
	check("c14_rest_gone", !exists(other));
	check("c14_message", message_has("Permission denied"));
	(void)chmod(locked, 0700);
	end();
}

/* C15: a drop on the Trash is judged the same way. */
static void
test_drop_on_trash(
	struct kl_text *text,
	const char *work_dir)
{
	struct fm_mounts_server servers[2];
	char nas[FM_PATH_MAX];
	char ro[FM_PATH_MAX];
	char file[FM_PATH_MAX];
	char read_only[FM_PATH_MAX];
	char plain[FM_PATH_MAX];
	char *paths[1];

	begin(text, work_dir, "c15");
	join(nas, test_servers, "nas");
	join(ro, test_servers, "ro");
	join(file, nas, "a.txt");
	join(read_only, ro, "b.txt");
	join(plain, test_servers, "nas2/c.txt");
	write_file(file, "a");
	write_file(read_only, "b");
	write_file(plain, "c");
	servers[0].path = nas;
	servers[0].writable = 1;
	servers[1].path = ro;
	servers[1].writable = 0;
	servers_told(2, servers);
	test_app.drop_operation = FM_TASK_TRASH;

	/* A writable server's: asked about, then deleted for good. */
	paths[0] = file;
	fm_drop_perform(&test_app, paths, 1U);
	check("c15_dialog", test_app.dialog == FM_DIALOG_DELETE_SERVER && exists(file));
	fm_action_confirm(&test_app, 1);
	run_tasks();
	check("c15_gone", !exists(file));

	/* A read-only server's: refused. */
	test_app.message[0] = '\0';
	paths[0] = read_only;
	fm_drop_perform(&test_app, paths, 1U);
	check("c15_refused", test_app.dialog == FM_DIALOG_NONE && test_app.task_count == 0);
	check("c15_message", message_has("Read-only file system"));
	run_tasks();
	check("c15_kept", content_is(read_only, "b"));

	/* One no server's: the trash. */
	paths[0] = plain;
	fm_drop_perform(&test_app, paths, 1U);
	check("c15_no_dialog", test_app.dialog == FM_DIALOG_NONE);
	run_tasks();
	check("c15_trashed", !exists(plain) && trashed("c.txt", "c"));
	end();
}

/* C16: each allocation failing in turn leaves everything where it was. */
static void
test_no_memory(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const names[] = { "a.txt", "b.txt" };
	struct fm_mounts_server servers[1];
	char nas[FM_PATH_MAX];
	char a[FM_PATH_MAX];
	char b[FM_PATH_MAX];
	int count;

	begin(text, work_dir, "c16");
	join(nas, test_servers, "nas");
	join(a, nas, "a.txt");
	join(b, nas, "b.txt");
	write_file(a, "a");
	write_file(b, "b");
	servers[0].path = nas;
	servers[0].writable = 1;
	servers_told(1, servers);
	go(nas, 2U);
	select_named(names, 2U);

	for (count = 0; count < 64; count++) {
		test_fail_after = count;
		fm_action_trash(&test_app);
		if (test_app.dialog == FM_DIALOG_DELETE_SERVER && test_fail_after >= 0)
			break;
		test_fail_after = -1;
		check("c16_nothing", test_app.dialog == FM_DIALOG_NONE && test_app.task_count == 0 && exists(a) && exists(b));
	}
	test_fail_after = -1;
	check("c16_failures", count >= 3 && count < 64);
	fm_action_confirm(&test_app, 0);
	end();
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
	int error;

	if (argc < 4) {
		fprintf(stderr, "usage: %s FONT FALLBACK WORKDIR\n", argv[0]);
		return 2;
	}
	setenv("TZ", "UTC", 1);
	tzset();
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "files-server-delete: FAIL (fonts)\n");
		return 2;
	}
	fm_palette_set();

	test_without_answers(&text, argv[3]);
	test_ask_and_delete(&text, argv[3]);
	test_read_only(&text, argv[3]);
	test_doubt(&text, argv[3]);
	test_mixed(&text, argv[3]);
	test_changed_while_asked(&text, argv[3]);
	test_mount_itself(&text, argv[3]);
	test_links(&text, argv[3]);
	test_boundary(&text, argv[3]);
	test_failure_midway(&text, argv[3]);
	test_drop_on_trash(&text, argv[3]);
	test_no_memory(&text, argv[3]);

	kl_text_close(&text);

	printf("files-server-delete: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("files-server-delete: FAIL (%u)\n", test_failures);
		return 1;
	}
	printf("files-server-delete: PASS\n");
	return 0;
}
