/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cloudsync daemon as a whole, over the kernel that is not there
 * (tests/cloud-kernel-fake.c), accountd-fake and the fake OneDrive and Google
 * Drive: what the daemon shows, what programs write into it and what reaches
 * the services, across restarts, kills, a refused mount, a pause and a
 * removal.
 *
 * The same program is the daemon (--daemon): a thread reads the programs'
 * operations from standard input, one a line, tab separated, and answers each
 * with "ok ..." or "err N".  A script of tests/cloud-run-host-test.sh starts
 * it.
 */

#include "userland/desktop/cloudsync/control.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mediastorage/json.h"
#include "userland/desktop/portable.h"

#include "tests/cloud-daemon-driver.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define KILLS		20
#define FILES_MAX	128
#define SMALL_FILES	20
#define BIG_FILES	2		/* one more than the daemon's thread and one sender could take */
#define BIG_MIB		100
#define FILL_MS		180000		/* writing it through the fake kernel, with the sanitizers */
/* These two only end a test that is stuck: the waits are for the state itself. */
#define CUT_SENT_MS	180000		/* a write cut off is sent again after 5, 30, then 120 s of real time */
#define RESCUED_MS	60000

/* One file a kill test wrote and what it may hold at the service. */
struct written {
	char name[64];
	char content[64];
	char other[64];		/* a rewrite that was not answered */
	int answered;
};

static int wanted(const char *only, const char *name);
static void test_read_write(int google);
static void test_offline_restart(void);
static void test_kills(void);
static void check_no_extras(const struct written *files, int count);
static void test_busy_mount(void);
static void test_pause_and_place(void);
static void test_removal(void);
static void test_two_accounts(void);
static void test_place(void);
static void test_place_none(void);
static void test_place_first(void);
static void test_place_existing(void);
static void test_place_moved_record(void);
static void test_place_refused(const char *how);
static void expect_no_mount(struct ol_watch *watch);
static void expect_reason(struct ol_watch *watch, const char *reason);
static void test_rescue(void);
static void test_restored_language(void);
static int server_has_copy(const char *start);
static void test_rescue_shared(void);
static int wait_rescued(const char *folder, const char *text, int want);
static void rescue_stray(const struct place *place, struct child *child, const char *file, const char *folder);
static void measure_idle(void);
static void test_parallel(void);
static void test_damaged_wait(void);
static void test_rescue_full(void);
static void test_room(void);
static void test_numbers(void);
static uint64_t node_of(struct child *child, const char *mount, const char *path);
static int getattr_wait(struct child *child, const char *mount, uint64_t node, int want);
static int64_t status_done(struct ol_watch *watch, const char *id);
static int status_work(struct ol_watch *watch, const char *id, struct ol_work *work);
static void check_downloading(struct child *child, const struct place *place);
static void *sample_work(void *argument);
static int64_t wait_up_all(struct ol_watch *watch, const char *id, int64_t at_least, int timeout_ms);
static void check_sent_once(void);
static int delay_only_big(int set);
static char *damaged_value(const char *account);
static int cache_files(const char *account, const char *folder);

/* Runs the daemon when told so, else the whole test. */
int
main(
	int argc,
	char **argv)
{
	const char *only;

	if (argc == 2 && strcmp(argv[1], "--daemon") == 0) {
		daemon_script();
		return cloudsync_main(1, argv);
	}
	if (argc != 8) {
		fprintf(stderr, "usage: %s ACCT_FAKE HOMES CA GRAPH_PORT GRAPH_CTRL GOOGLE_PORT GOOGLE_CTRL\n", argv[0]);
		return 2;
	}
	self_path = argv[0];
	fake_acct_path = argv[1];
	homes_path = argv[2];
	ca_path = argv[3];
	graph_port = (unsigned)atoi(argv[4]);
	graph_ctrl = (unsigned)atoi(argv[5]);
	google_port = (unsigned)atoi(argv[6]);
	google_ctrl = (unsigned)atoi(argv[7]);
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	only = getenv("CLOUD_RUN_ONLY");
	if (only != NULL && strcmp(only, "measure") == 0) {
		measure_idle();
		return 0;
	}
	/* One scenario alone when CLOUD_RUN_ONLY names it. */
	if (wanted(only, "onedrive"))
		test_read_write(0);
	if (wanted(only, "google"))
		test_read_write(1);
	if (wanted(only, "offline"))
		test_offline_restart();
	if (wanted(only, "kills"))
		test_kills();
	if (wanted(only, "busy"))
		test_busy_mount();
	if (wanted(only, "pause"))
		test_pause_and_place();
	if (wanted(only, "removal"))
		test_removal();
	if (wanted(only, "two"))
		test_two_accounts();
	if (wanted(only, "place"))
		test_place();
	if (wanted(only, "rescue"))
		test_rescue();
	if (wanted(only, "shared"))
		test_rescue_shared();
	if (wanted(only, "restored"))
		test_restored_language();
	if (wanted(only, "parallel"))
		test_parallel();
	if (wanted(only, "damaged"))
		test_damaged_wait();
	if (wanted(only, "full"))
		test_rescue_full();
	if (wanted(only, "room"))
		test_room();
	if (wanted(only, "numbers"))
		test_numbers();

	if (failures != 0) {
		printf("cloud-run-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("cloud-run-test: PASS\n");
	return 0;
}

/* What a thread saw of the sends' work while they went, on a watch of its own. */
struct work_sample {
	struct ol_watch *watch;
	const char *id;
	int stop;		/* atomic */
	unsigned changes;	/* the statuses the watch heard of */
	unsigned looks;		/* the looks with changes on the way */
	int percent;		/* the highest of the batch under way; -1: none */
	int highest;		/* the highest of all */
	int fell;		/* 1: the percent went down within a batch */
	int over;		/* 1: above 99 */
};

/* 1 when a scenario is to run: all of them, or the one named. */
static int
wanted(
	const char *only,
	const char *name)
{
	return only == NULL || only[0] == '\0' || strcmp(only, name) == 0;
}

/* The mounts answer must name the mount with its service. */
static void
expect_mount(
	struct ol_watch *watch,
	const char *id,
	const char *service,
	const char *mount)
{
	struct mj_value *root;
	struct mj_value *array;
	struct mj_value *entry;
	const char *found_id;
	const char *found_service;
	const char *found_path;
	char *answer;
	int64_t deadline;
	int found;

	deadline = mono_ms() + 10000;
	found = 0;
	while (found == 0 && mono_ms() < deadline) {
		answer = NULL;
		if (control(watch, OP_MOUNTS, "{}", &answer) == 0 && answer != NULL) {
			root = NULL;
			if (ol_json_parse(answer, strlen(answer), &root) == 0) {
				array = ol_json_array(root, "mounts");
				for (entry = array != NULL ? array->child : NULL; entry != NULL; entry = entry->next) {
					found_id = ol_json_text(entry, "account");
					found_service = ol_json_text(entry, "service");
					found_path = ol_json_text(entry, "path");
					if (found_id != NULL && found_service != NULL && found_path != NULL &&
					    strcmp(found_id, id) == 0 && strcmp(found_service, service) == 0 &&
					    strcmp(found_path, mount) == 0)
						found = 1;
				}
				mj_free(root);
			}
		}
		free(answer);
		if (found == 0)
			sleep_ms(20);
	}
	CHECK(found == 1);
}

/* Reads, writes and removals through the mount reach the service and back. */
static void
test_read_write(
	int google)
{
	struct place place;
	struct child child;
	struct child second;
	struct place fresh;
	struct ol_watch *watch;
	const char *service;
	char accounts[256];
	char answer[LINE_ROOM];
	pid_t accountd;
	pid_t other;
	unsigned ctrl;
	int64_t start;

	printf("== test_read_write %s\n", google != 0 ? "google" : "onedrive");
	service = google != 0 ? "Google Drive" : "OneDrive";
	ctrl = google != 0 ? google_ctrl : graph_ctrl;
	if (google != 0)
		seed_google();
	else
		seed_graph();
	(void)snprintf(accounts, sizeof(accounts), ID_A "\t%d\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n", google != 0 ? 3 : 1);
	make_place(&place, service, accounts);
	accountd = start_accountd(&place);
	start = mono_ms();
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	expect_mount(watch, ID_A, service, place.mount);
	printf("mounted after %lld ms\n", (long long)(mono_ms() - start));
	wait_mounted(&child, place.mount);

	/* What is at the service. */
	CHECK(command(&child, answer, sizeof(answer), "list\t%s\t", place.mount) == 0);
	CHECK(strcmp(answer, "zq-a.txt,zq-b.txt,zq-sub") == 0);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");
	expect_cat(&child, place.mount, "zq-sub/zq-c.txt", "charlie");
	CHECK(command(&child, answer, sizeof(answer), "space\t%s", place.mount) == 0);
	CHECK(strcmp(answer, "0") != 0);

	/* Made, rewritten and removed. */
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-new.txt\tnew text", place.mount) == 0);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-a.txt\tchanged", place.mount) == 0);
	CHECK(command(&child, NULL, 0U, "rm\t%s\tzq-b.txt", place.mount) == 0);
	CHECK(command(&child, NULL, 0U, "mkdir\t%s\tzq-dir", place.mount) == 0);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-dir/zq-in.txt\tinside", place.mount) == 0);
	CHECK(wait_server_file(ctrl, google, "zq-new.txt", 8, 20000) == 1);
	CHECK(wait_server_file(ctrl, google, "zq-a.txt", 7, 20000) == 1);
	CHECK(wait_server_gone(ctrl, google, "zq-b.txt", 20000) == 1);
	CHECK(wait_server_file(ctrl, google, "zq-in.txt", 6, 20000) == 1);
	CHECK(wait_phase(watch, ID_A, "idle", 10000) == 1);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);

	/* A home that saw none of it reads the same from the service. */
	make_place(&fresh, service, accounts);
	other = start_accountd(&fresh);
	start_daemon(&second, &fresh, NULL);
	wait_mounted(&second, fresh.mount);
	if (google == 0)
		check_downloading(&second, &fresh);
	expect_cat(&second, fresh.mount, "zq-new.txt", "new text");
	expect_cat(&second, fresh.mount, "zq-a.txt", "changed");
	expect_cat(&second, fresh.mount, "zq-dir/zq-in.txt", "inside");
	stop_daemon(&second);
	(void)kill(other, SIGTERM);
	(void)waitpid(other, NULL, 0);
}

/*
 * Two files asked to be downloaded now: the status counts them while they come,
 * its percent only grows, and it says nothing once both are there.
 */
static void
check_downloading(
	struct child *child,
	const struct place *place)
{
	struct ol_watch *watch;
	struct ol_work work;
	char request[600];
	int64_t deadline;
	int highest;
	int both_waiting;
	int one_came;
	int gone;
	int error;

	deadline = mono_ms() + 30000;
	do {
		error = command(child, NULL, 0U, "node\t%s\tzq-sub/zq-c.txt", place->mount);
		if (error != 0)
			sleep_ms(50);
	} while (error != 0 && mono_ms() < deadline);
	CHECK(error == 0);

	/* The first comes after 2 s, the second after 5 s; both are 7 bytes. */
	watch = open_watch(place);
	ctrl_post(graph_ctrl, "/plan", "{\"rules\":["
		  "{\"method\":\"GET\",\"path\":\"^/dl/F1$\",\"count\":null,\"do\":{\"delay_ms\":2000}},"
		  "{\"method\":\"GET\",\"path\":\"^/dl/F3$\",\"count\":null,\"do\":{\"delay_ms\":5000}}]}");
	(void)snprintf(request, sizeof(request), "{\"path\":\"%s/zq-a.txt\"}", place->mount);
	CHECK(control(watch, CL_OP_DOWNLOAD, request, NULL) == 0);
	(void)snprintf(request, sizeof(request), "{\"path\":\"%s/zq-sub/zq-c.txt\"}", place->mount);
	CHECK(control(watch, CL_OP_DOWNLOAD, request, NULL) == 0);

	/* Every status until the work is over again. */
	highest = -1;
	both_waiting = 0;
	one_came = 0;
	gone = 0;
	deadline = mono_ms() + 30000;
	while (gone == 0 && mono_ms() < deadline) {
		ol_work_clear(&work);
		if (status_work(watch, ID_A, &work) == 1) {
			if (work.down_all != 0) {
				CHECK(work.down_all == 2);
				CHECK(work.down_percent >= highest);
				CHECK(work.percent == work.down_percent);
				highest = work.down_percent;
				if (work.down_files == 0)
					both_waiting = 1;
				if (work.down_files == 1 && work.down_percent == 50)
					one_came = 1;
			} else if (one_came != 0) {
				gone = 1;
				CHECK(work.down_percent == -1 && work.percent == -1);
			}
		}
		sleep_ms(100);
	}
	CHECK(both_waiting == 1);
	CHECK(one_came == 1);
	CHECK(gone == 1);
	ctrl_post(graph_ctrl, "/plan", "{\"rules\":[]}");
	ol_watch_close(watch);
}

/* Written while the service is away, read after a restart, then sent once. */
static void
test_offline_restart(void)
{
	struct place place;
	struct child child;
	char name[64];
	char content[64];
	pid_t accountd;
	int i;

	printf("== test_offline_restart\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");

	cut_service(graph_ctrl, 1);
	for (i = 0; i < 5; i++) {
		(void)snprintf(name, sizeof(name), "zq-off%d.txt", i);
		(void)snprintf(content, sizeof(content), "offline %d", i);
		CHECK(command(&child, NULL, 0U, "write\t%s\t%s\t%s", place.mount, name, content) == 0);
	}
	stop_daemon(&child);

	/* The list is there at once, and what was written is read. */
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	expect_cat(&child, place.mount, "zq-off3.txt", "offline 3");
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");

	cut_service(graph_ctrl, 0);
	for (i = 0; i < 5; i++) {
		(void)snprintf(name, sizeof(name), "zq-off%d.txt", i);
		CHECK(wait_server_file(graph_ctrl, 0, name, 9, CUT_SENT_MS) == 1);
	}
	sleep_ms(300);
	for (i = 0; i < 5; i++) {
		(void)snprintf(name, sizeof(name), "zq-off%d.txt", i);
		CHECK(server_file(graph_ctrl, 0, name, NULL) == 1);
	}
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/*
 * Twenty kills while files are written, sent and just closed: every write the
 * daemon answered arrives with its bytes.
 */
static void
test_kills(void)
{
	static struct written files[FILES_MAX];
	struct place place;
	struct place fresh;
	struct child child;
	struct child second;
	struct ol_watch *watch;
	char answer[LINE_ROOM];
	pid_t accountd;
	pid_t other;
	int count;
	int sent_first;
	int rewritten;
	int round;
	int i;
	int error;

	printf("== test_kills\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	count = 0;
	srand(12345);
	for (round = 0; round < KILLS; round++) {
		start_daemon(&child, &place, NULL);
		wait_mounted(&child, place.mount);

		/* One file answered, then one more and sometimes a rewrite, then the kill. */
		sent_first = count;
		(void)snprintf(files[count].name, sizeof(files[count].name), "zq-k%02d-0.txt", round);
		(void)snprintf(files[count].content, sizeof(files[count].content), "first %d", round);
		error = command(&child, NULL, 0U, "write\t%s\t%s\t%s", place.mount, files[count].name, files[count].content);
		CHECK(error == 0);
		files[count].answered = error == 0;
		count++;
		rewritten = -1;
		if (round % 4 == 3 && sent_first >= 2) {
			rewritten = rand() % sent_first;
			(void)snprintf(files[rewritten].other, sizeof(files[rewritten].other), "rewritten %d", round);
		}
		(void)snprintf(files[count].name, sizeof(files[count].name), "zq-k%02d-1.txt", round);
		(void)snprintf(files[count].content, sizeof(files[count].content), "second %d", round);
		files[count].answered = 0;
		sleep_ms(rand() % 300);
		send_line(&child, "write\t%s\t%s\t%s", place.mount, files[count].name, files[count].content);
		if (rewritten >= 0)
			send_line(&child, "write\t%s\t%s\t%s", place.mount, files[rewritten].name, files[rewritten].other);
		sleep_ms(rand() % 40);
		kill_daemon(&child);
		error = read_answer(&child, answer, sizeof(answer), 2000);
		if (error == 0) {
			files[count].answered = 1;
			if (rewritten >= 0 && read_answer(&child, answer, sizeof(answer), 2000) == 0) {
				memcpy(files[rewritten].content, files[rewritten].other, sizeof(files[rewritten].content));
				files[rewritten].other[0] = '\0';
			}
		}
		(void)close(child.from);
		count++;
	}

	/* A last run delivers what is left. */
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	for (i = 0; i < count; i++) {
		if (files[i].answered == 0 || files[i].other[0] != '\0')
			continue;
		if (wait_server_file(graph_ctrl, 0, files[i].name, (int64_t)strlen(files[i].content), 60000) != 1)
			printf("kill file %d did not arrive\n", i);
		CHECK(wait_server_file(graph_ctrl, 0, files[i].name, (int64_t)strlen(files[i].content), 1000) == 1);
	}
	watch = open_watch(&place);
	CHECK(wait_phase(watch, ID_A, "idle", 60000) == 1);
	ol_watch_close(watch);
	check_no_extras(files, count);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);

	/* The bytes, from a home that saw none of it. */
	make_place(&fresh, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	other = start_accountd(&fresh);
	start_daemon(&second, &fresh, NULL);
	wait_mounted(&second, fresh.mount);
	for (i = 0; i < count; i++) {
		if (files[i].answered == 0)
			continue;
		if (files[i].other[0] == '\0') {
			expect_cat(&second, fresh.mount, files[i].name, files[i].content);
			continue;
		}

		/* A rewrite that was not answered may or may not have been kept. */
		sleep_ms(100);
		error = command(&second, answer, sizeof(answer), "cat\t%s\t%s", fresh.mount, files[i].name);
		CHECK(error == 0 && (strcmp(answer, files[i].content) == 0 || strcmp(answer, files[i].other) == 0));
	}
	stop_daemon(&second);
	(void)kill(other, SIGTERM);
	(void)waitpid(other, NULL, 0);
}

/*
 * After the kills the service holds no file twice, and none but those written
 * and the copies the daemon names for a conflict or a recovery.
 */
static void
check_no_extras(
	const struct written *files,
	int count)
{
	struct mj_value *root;
	struct mj_value *items;
	struct mj_value *item;
	const char *found;
	char *text;
	int gone;
	int matches;
	int copies;
	int i;

	text = ctrl_http(graph_ctrl, "GET", "/data", NULL);
	CHECK(text != NULL);
	if (text == NULL)
		return;
	root = NULL;
	CHECK(ol_json_parse(text, strlen(text), &root) == 0);
	free(text);
	if (root == NULL)
		return;
	items = ol_json_object(root, "items");
	copies = 0;
	for (item = items != NULL ? items->child : NULL; item != NULL; item = item->next) {
		found = ol_json_text(item, "name");
		gone = 0;
		(void)ol_json_boolean(item, "deleted", &gone);
		if (found == NULL || gone != 0 || strncmp(found, "zq-k", 4) != 0)
			continue;
		if (strstr(found, " (Conflict ") != NULL || strstr(found, " (Restored ") != NULL) {
			copies++;
			continue;
		}
		matches = 0;
		for (i = 0; i < count; i++) {
			if (strcmp(files[i].name, found) == 0)
				matches++;
		}
		CHECK(matches == 1);
		CHECK(server_file(graph_ctrl, 0, found, NULL) == 1);
	}
	mj_free(root);
	printf("conflict or recovery copies after the kills: %d\n", copies);
}

/* A digest of the table's keys of one prefix, and of the files of a folder. */
static unsigned long long
digest_bytes(
	unsigned long long digest,
	const void *bytes,
	size_t length)
{
	const unsigned char *at;
	size_t i;

	at = bytes;
	for (i = 0; i < length; i++)
		digest = (digest ^ at[i]) * 1099511628211ULL;
	return digest;
}

/* What a refused mount must leave as it was: k/ of the table, edit/ and cache/. */
static unsigned long long
account_digest(
	const struct place *place,
	int *files)
{
	struct ol_db *db;
	struct dirent *entry;
	DIR *directory;
	FILE *file;
	char account[400];
	char path[800];
	char key[OL_DB_KEY_MAX + 1U];
	char cursor[OL_DB_KEY_MAX + 1U];
	char bytes[4096];
	const char *folders[2] = { "edit", "cache" };
	void *value;
	size_t length;
	size_t got;
	unsigned long long digest;
	int has_cursor;
	int i;

	digest = 1469598103934665603ULL;
	*files = 0;
	(void)snprintf(account, sizeof(account), "%s/.local/share/keiland/cloud/" ID_A, place->home);
	(void)snprintf(path, sizeof(path), "%s/data.db", account);
	db = NULL;
	CHECK(ol_db_open(path, 0U, &db, NULL) == 0);
	has_cursor = 0;
	while (db != NULL && ol_db_next(db, "k/", has_cursor != 0 ? cursor : NULL, key, sizeof(key)) == 0) {
		digest = digest_bytes(digest, key, strlen(key));
		value = NULL;
		length = 0U;
		if (ol_db_get(db, key, &value, &length) == 0)
			digest = digest_bytes(digest, value, length);
		free(value);
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;
	}
	ol_db_close(db);
	for (i = 0; i < 2; i++) {
		(void)snprintf(path, sizeof(path), "%s/%s", account, folders[i]);
		directory = opendir(path);
		if (directory == NULL)
			continue;
		while ((entry = readdir(directory)) != NULL) {
			if (entry->d_name[0] == '.')
				continue;
			(*files)++;
			digest = digest_bytes(digest, entry->d_name, strlen(entry->d_name));
			(void)snprintf(path, sizeof(path), "%s/%s/%s", account, folders[i], entry->d_name);
			file = fopen(path, "r");
			if (file == NULL)
				continue;
			while ((got = fread(bytes, 1U, sizeof(bytes), file)) > 0U)
				digest = digest_bytes(digest, bytes, got);
			(void)fclose(file);
		}
		(void)closedir(directory);
	}
	return digest;
}

/* A mount refused twice leaves the store and the table as they were. */
static void
test_busy_mount(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	unsigned long long before;
	unsigned long long after;
	int files;
	int files_after;
	pid_t accountd;
	int64_t began;

	printf("== test_busy_mount\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");
	cut_service(graph_ctrl, 1);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-keep.txt\tkept bytes", place.mount) == 0);
	sleep_ms(300);
	stop_daemon(&child);
	before = account_digest(&place, &files);
	CHECK(files > 0);

	/* The begin and the next 29 tries are refused; the account waits, untouched. */
	start_daemon(&child, &place, "30");
	began = mono_ms();
	watch = open_watch(&place);
	CHECK(wait_phase(watch, ID_A, "waiting", 10000) == 1);
	after = account_digest(&place, &files_after);
	CHECK(before == after && files == files_after);

	/* The service comes back while still busy: a first call cut would set a long wait. */
	cut_service(graph_ctrl, 0);

	/* Then it mounts soon after the mount is free, and the file arrives. */
	wait_mounted(&child, place.mount);
	CHECK(mono_ms() - began < 10000);
	expect_cat(&child, place.mount, "zq-keep.txt", "kept bytes");
	CHECK(wait_server_file(graph_ctrl, 0, "zq-keep.txt", 10, 30000) == 1);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* A pause holds the writes, not the reading; a file at the mount's name stays. */
static void
test_pause_and_place(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	struct stat status;
	char path[600];
	char second[600];
	char text[32];
	FILE *file;
	pid_t accountd;

	printf("== test_pause_and_place\n");
	seed_graph();
	make_place(&place, "OneDrive 2", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)snprintf(path, sizeof(path), "%s/Cloud", place.home);
	CHECK(mkdir(path, 0700) == 0);
	(void)snprintf(path, sizeof(path), "%s/Cloud/OneDrive", place.home);
	write_text(path, "mine");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	expect_mount(watch, ID_A, "OneDrive", place.mount);
	wait_mounted(&child, place.mount);
	CHECK(stat(path, &status) == 0 && S_ISREG(status.st_mode));
	memset(text, 0, sizeof(text));
	file = fopen(path, "r");
	CHECK(file != NULL);
	if (file != NULL) {
		(void)fread(text, 1U, sizeof(text) - 1U, file);
		(void)fclose(file);
	}
	CHECK(strcmp(text, "mine") == 0);

	CHECK(control(watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(watch, ID_A, "paused", 5000) == 1);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-p.txt\tpaused", place.mount) == 0);
	expect_cat(&child, place.mount, "zq-b.txt", "beta");
	sleep_ms(1500);
	CHECK(server_file(graph_ctrl, 0, "zq-p.txt", NULL) == 0);
	CHECK(control(watch, OL_OP_RESUME, "{}", NULL) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-p.txt", 6, 30000) == 1);
	(void)snprintf(second, sizeof(second), "%s/.local/share/keiland/cloud/" ID_A "/data.db", place.home);
	CHECK(stat(second, &status) == 0);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* An account with unsent changes is not forgotten; one without is. */
static void
test_removal(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	struct stat status;
	struct mj_value *root;
	char account[600];
	char request[256];
	char *answer;
	int64_t through;
	int64_t deadline;
	pid_t accountd;
	int error;
	const char *name;
	char kept[900];
	char content[16];
	int descriptor;

	printf("== test_removal\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	wait_mounted(&child, place.mount);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");
	(void)snprintf(account, sizeof(account), "%s/.local/share/keiland/cloud/" ID_A, place.home);

	cut_service(graph_ctrl, 1);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-u.txt\tunsent", place.mount) == 0);
	sleep_ms(300);
	CHECK(control(watch, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", NULL) == 0);
	answer = NULL;
	CHECK(control(watch, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", &answer) == 0);
	through = -1;
	root = NULL;
	if (answer != NULL && ol_json_parse(answer, strlen(answer), &root) == 0) {
		(void)ol_json_integer(root, "through", &through);
		mj_free(root);
	}
	free(answer);
	/* What is not sent is copied into the home before the account could go. */
	answer = NULL;
	CHECK(control(watch, OL_OP_KEEP, "{\"account\":\"" ID_A "\"}", &answer) == 0);
	name = NULL;
	root = NULL;
	if (answer != NULL && ol_json_parse(answer, strlen(answer), &root) == 0)
		name = ol_json_text(root, "name");
	(void)snprintf(kept, sizeof(kept), "%s/Documents/%s/zq-u.txt", place.home, name != NULL ? name : "");
	mj_free(root);
	free(answer);
	memset(content, 0, sizeof(content));
	descriptor = open(kept, O_RDONLY);
	CHECK(descriptor >= 0);
	if (descriptor >= 0) {
		CHECK(read(descriptor, content, sizeof(content) - 1U) == 6);
		(void)close(descriptor);
	}
	CHECK(strcmp(content, "unsent") == 0);
	CHECK(stat(account, &status) == 0);
	CHECK(control(watch, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", NULL) == 0);

	/* Sent, then nothing is only here and the account may go.  A call cut before holds for half a minute. */
	cut_service(graph_ctrl, 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-u.txt", 6, 90000) == 1);
	deadline = mono_ms() + 20000;
	for (;;) {
		CHECK(control(watch, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", NULL) == 0);
		answer = NULL;
		CHECK(control(watch, OL_OP_UNSENT, "{\"account\":\"" ID_A "\"}", &answer) == 0);
		through = -1;
		root = NULL;
		if (answer != NULL && ol_json_parse(answer, strlen(answer), &root) == 0) {
			(void)ol_json_integer(root, "through", &through);
			mj_free(root);
		}
		free(answer);
		(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"through\":%lld,\"stay\":\"\"}", (long long)through);
		error = control(watch, OL_OP_FORGET, request, NULL);
		if (error == 0 || mono_ms() >= deadline)
			break;
		CHECK(control(watch, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
		sleep_ms(300);
	}
	CHECK(error == 0);
	write_text(place.accounts, "");
	(void)kill(accountd, SIGHUP);
	deadline = mono_ms() + 10000;
	while (stat(account, &status) == 0 && mono_ms() < deadline)
		sleep_ms(50);
	CHECK(stat(account, &status) != 0);
	CHECK(stat(place.mount, &status) != 0);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* Two accounts are two mounts. */
static void
test_two_accounts(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	char google[600];
	pid_t accountd;

	printf("== test_two_accounts\n");
	seed_graph();
	seed_google();
	make_place(&place, "OneDrive",
		   ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n"
		   ID_B "\t3\t4\t0\tbob@example.com\tbob\tTOK_SECRET_2\t3600\n");
	(void)snprintf(google, sizeof(google), "%s/Cloud/Google Drive", place.home);
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	expect_mount(watch, ID_A, "OneDrive", place.mount);
	expect_mount(watch, ID_B, "Google Drive", google);
	wait_mounted(&child, place.mount);
	wait_mounted(&child, google);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");
	expect_cat(&child, google, "zq-a.txt", "alpha");
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/*
 * The mounts are in ~/Cloud, made at the first mount; anything else at that
 * name, or a ~/Cloud that cannot be written, leaves the account unmounted and
 * nothing of it is put directly in the home.
 */
static void
test_place(void)
{
	printf("== test_place\n");
	test_place_none();
	test_place_first();
	test_place_existing();
	test_place_moved_record();
	test_place_refused("file");
	test_place_refused("link");
	test_place_refused("replaced");
	if (getuid() == 0) {
		printf("test_place: permission cases skipped as root\n");
		return;
	}
	test_place_refused("uncreatable");
	test_place_refused("unwritable");
}

/* With no account, ~/Cloud is not made. */
static void
test_place_none(void)
{
	struct place place;
	struct child child;
	struct stat status;
	char path[600];
	pid_t accountd;

	make_place(&place, "OneDrive", "");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	sleep_ms(300);
	(void)snprintf(path, sizeof(path), "%s/Cloud", place.home);
	CHECK(lstat(path, &status) != 0);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* The first mount makes ~/Cloud for the user only; its name is not translated. */
static void
test_place_first(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	struct stat status;
	char path[600];
	pid_t accountd;

	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	(void)setenv("CLOUD_RUN_LANG", "1", 1);
	start_daemon(&child, &place, NULL);
	(void)unsetenv("CLOUD_RUN_LANG");
	watch = open_watch(&place);
	expect_mount(watch, ID_A, "OneDrive", place.mount);
	wait_mounted(&child, place.mount);
	(void)snprintf(path, sizeof(path), "%s/Cloud", place.home);
	CHECK(lstat(path, &status) == 0 && S_ISDIR(status.st_mode));
	CHECK((status.st_mode & 07777) == 0700);
	(void)snprintf(path, sizeof(path), "%s/OneDrive", place.home);
	CHECK(lstat(path, &status) != 0);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* A ~/Cloud of the user's own is used as it is. */
static void
test_place_existing(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	struct stat status;
	char path[600];
	pid_t accountd;

	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)snprintf(path, sizeof(path), "%s/Cloud", place.home);
	CHECK(mkdir(path, 0700) == 0);
	CHECK(chmod(path, 0755) == 0);
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	expect_mount(watch, ID_A, "OneDrive", place.mount);
	wait_mounted(&child, place.mount);
	CHECK(lstat(path, &status) == 0 && (status.st_mode & 07777) == 0755);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* A kept place outside ~/Cloud is not used again, and is left as it is. */
static void
test_place_moved_record(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	struct ol_db *db;
	struct ol_batch *batch;
	struct stat status;
	char table[600];
	char old[600];
	unsigned damaged;
	pid_t accountd;

	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	stop_daemon(&child);

	(void)snprintf(old, sizeof(old), "%s/OneDrive", place.home);
	CHECK(mkdir(old, 0700) == 0);
	(void)snprintf(table, sizeof(table), "%s/.local/share/keiland/cloud/" ID_A "/data.db", place.home);
	db = NULL;
	batch = NULL;
	damaged = 0U;
	CHECK(ol_db_open(table, OL_DB_WRITE, &db, &damaged) == 0);
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, "k/mount", old, strlen(old)) == 0);
	CHECK(ol_db_commit(db, batch) == 0);
	ol_batch_free(batch);
	ol_db_close(db);

	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	expect_mount(watch, ID_A, "OneDrive", place.mount);
	wait_mounted(&child, place.mount);
	CHECK(lstat(old, &status) == 0 && S_ISDIR(status.st_mode) && (status.st_mode & 07777) == 0700);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/*
 * The account is not mounted when ~/Cloud is a file, a link, a link put there
 * after the place was kept, cannot be made, or cannot be written.
 */
static void
test_place_refused(
	const char *how)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	struct stat status;
	char cloud[600];
	char other[600];
	char inner[700];
	char local[600];
	const char *reason;
	int replaced;
	pid_t accountd;

	printf("-- refused: %s\n", how);
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	(void)snprintf(cloud, sizeof(cloud), "%s/Cloud", place.home);
	(void)snprintf(other, sizeof(other), "%s/elsewhere", place.home);
	accountd = start_accountd(&place);
	replaced = strcmp(how, "replaced") == 0;
	if (replaced) {
		start_daemon(&child, &place, NULL);
		wait_mounted(&child, place.mount);
		stop_daemon(&child);
		CHECK(rename(cloud, other) == 0);
		CHECK(symlink(other, cloud) == 0);
	}
	if (strcmp(how, "file") == 0)
		write_text(cloud, "mine");
	if (strcmp(how, "link") == 0) {
		CHECK(mkdir(other, 0700) == 0);
		CHECK(symlink(other, cloud) == 0);
	}
	if (strcmp(how, "uncreatable") == 0) {
		(void)snprintf(local, sizeof(local), "%s/.local", place.home);
		CHECK(mkdir(local, 0700) == 0);
		(void)snprintf(local, sizeof(local), "%s/.local/share", place.home);
		CHECK(mkdir(local, 0700) == 0);
		(void)snprintf(local, sizeof(local), "%s/.local/share/keiland", place.home);
		CHECK(mkdir(local, 0700) == 0);
		(void)snprintf(local, sizeof(local), "%s/.local/share/keiland/cloud", place.home);
		CHECK(mkdir(local, 0700) == 0);
		CHECK(chmod(place.home, 0500) == 0);
	}
	if (strcmp(how, "unwritable") == 0) {
		CHECK(mkdir(cloud, 0700) == 0);
		(void)snprintf(inner, sizeof(inner), "%s/OneDrive", cloud);
		CHECK(mkdir(inner, 0700) == 0);
		CHECK(chmod(cloud, 0500) == 0);
	}

	/* The account ends broken, as for any mount that cannot be made. */
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	CHECK(wait_phase(watch, ID_A, "broken", 20000) == 1);
	sleep_ms(300);
	expect_no_mount(watch);

	/* The status says why, and says it again after the account was tried again. */
	reason = "cloud_folder";
	if (strcmp(how, "uncreatable") == 0 || strcmp(how, "unwritable") == 0)
		reason = "cloud_access";
	expect_reason(watch, reason);
	sleep_ms(4000);
	expect_reason(watch, reason);

	(void)snprintf(inner, sizeof(inner), "%s/OneDrive", place.home);
	CHECK(lstat(inner, &status) != 0);
	if (strcmp(how, "file") == 0)
		CHECK(lstat(cloud, &status) == 0 && S_ISREG(status.st_mode) && status.st_size == 4);
	if (strcmp(how, "link") == 0 || replaced)
		CHECK(lstat(cloud, &status) == 0 && S_ISLNK(status.st_mode));
	if (strcmp(how, "link") == 0) {
		(void)snprintf(inner, sizeof(inner), "%s/OneDrive", other);
		CHECK(lstat(inner, &status) != 0);
	}
	if (strcmp(how, "uncreatable") == 0) {
		CHECK(lstat(cloud, &status) != 0);
		CHECK(chmod(place.home, 0700) == 0);
	}
	if (strcmp(how, "unwritable") == 0)
		CHECK(chmod(cloud, 0700) == 0);

	/* Once the folder can be used the account mounts, and the reason goes. */
	if (strcmp(how, "file") == 0)
		CHECK(rename(cloud, other) == 0);
	if (strcmp(how, "file") == 0 || strcmp(how, "unwritable") == 0) {
		wait_mounted(&child, place.mount);
		CHECK(wait_phase(watch, ID_A, "idle", 10000) == 1);
		expect_reason(watch, "");
	}
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* The status of the account gives reason as its trouble, "" for none. */
static void
expect_reason(
	struct ol_watch *watch,
	const char *reason)
{
	struct ol_status status;
	size_t at;
	int found;

	found = 0;
	(void)ol_watch_get(watch, 0U, &status);
	for (at = 0; status.running != 0 && at < status.count; at++) {
		if (strcmp(status.accounts[at].id, ID_A) != 0)
			continue;
		found = 1;
		CHECK(strcmp(status.accounts[at].error, reason) == 0);
	}
	CHECK(found == 1);
}

/* The mounts answer names no mount. */
static void
expect_no_mount(
	struct ol_watch *watch)
{
	struct mj_value *root;
	struct mj_value *array;
	char *answer;

	answer = NULL;
	CHECK(control(watch, OP_MOUNTS, "{}", &answer) == 0);
	root = NULL;
	CHECK(answer != NULL && ol_json_parse(answer, strlen(answer), &root) == 0);
	free(answer);
	if (root == NULL)
		return;
	array = ol_json_array(root, "mounts");
	CHECK(array != NULL && array->child == NULL);
	mj_free(root);
}

/*
 * A file a daemon before left without a record goes into ~/Documents, in a
 * folder named in the screen's language that is kept when the language
 * changes; with nothing to restore, ~/Documents is not made.
 */
static void
test_rescue(void)
{
	struct place place;
	struct child child;
	struct stat status;
	char documents[600];
	char english[700];
	pid_t accountd;

	printf("== test_rescue\n");
	seed_graph();

	/* English when no language is chosen. */
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	stop_daemon(&child);
	(void)snprintf(documents, sizeof(documents), "%s/Documents", place.home);
	CHECK(stat(documents, &status) != 0);
	rescue_stray(&place, &child, "00000000000000f1", "OneDrive Recovered Files");
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);

	/* Japanese, and the same folder when the language goes back to English. */
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	stop_daemon(&child);
	(void)setenv("CLOUD_RUN_LANG", "1", 1);
	rescue_stray(&place, &child, "00000000000000f2", "OneDrive \xe3\x81\x8b\xe3\x82\x89\xe6\x88\xbb\xe3\x81\x97\xe3\x81\x9f\xe3\x83\x95\xe3\x82\xa1\xe3\x82\xa4\xe3\x83\xab");
	(void)unsetenv("CLOUD_RUN_LANG");
	rescue_stray(&place, &child, "00000000000000f3", "OneDrive \xe3\x81\x8b\xe3\x82\x89\xe6\x88\xbb\xe3\x81\x97\xe3\x81\x9f\xe3\x83\x95\xe3\x82\xa1\xe3\x82\xa4\xe3\x83\xab");
	(void)snprintf(english, sizeof(english), "%s/Documents/OneDrive Recovered Files", place.home);
	CHECK(stat(english, &status) != 0);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/*
 * Two OneDrive accounts, each with a file of the same number left without a
 * record, share the folder: both are there after, and so is what an earlier
 * run put there, changed by the user since.
 */
static void
test_rescue_shared(void)
{
	struct place place;
	struct child child;
	struct stat status;
	char folder[600];
	char stray_a[700];
	char stray_b[700];
	char path[700];
	int64_t deadline;
	pid_t accountd;

	printf("== test_rescue_shared\n");
	seed_graph();
	make_place(&place, "OneDrive",
		   ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n"
		   ID_B "\t1\t4\t0\tbob@example.com\tbob\tTOK_SECRET_2\t3600\n");
	(void)snprintf(folder, sizeof(folder), "%s/Documents/OneDrive Recovered Files", place.home);
	(void)snprintf(stray_a, sizeof(stray_a), "%s/.local/share/keiland/cloud/" ID_A "/edit/0000000100000001", place.home);
	(void)snprintf(stray_b, sizeof(stray_b), "%s/.local/share/keiland/cloud/" ID_B "/edit/0000000100000001", place.home);
	accountd = start_accountd(&place);

	/* The first run makes the accounts' own folders. */
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/cloud/" ID_B "/edit", place.home);
	deadline = mono_ms() + 10000;
	while (stat(path, &status) != 0 && mono_ms() < deadline)
		sleep_ms(50);
	CHECK(stat(path, &status) == 0);
	stop_daemon(&child);

	/* The first account's alone, which the user then changes. */
	write_text(stray_a, "from the first run");
	start_daemon(&child, &place, NULL);
	CHECK(wait_rescued(folder, "from the first run", 1) == 1);
	stop_daemon(&child);
	(void)snprintf(path, sizeof(path), "%s/0000000100000001", folder);
	write_text(path, "changed by the user");

	/* Both accounts' in one run. */
	write_text(stray_a, "of the one account");
	write_text(stray_b, "of the other account");
	start_daemon(&child, &place, NULL);
	CHECK(wait_rescued(folder, NULL, 3) == 3);
	stop_daemon(&child);
	CHECK(wait_rescued(folder, "changed by the user", 1) == 1);
	CHECK(wait_rescued(folder, "of the one account", 1) == 1);
	CHECK(wait_rescued(folder, "of the other account", 1) == 1);
	CHECK(stat(stray_a, &status) != 0);
	CHECK(stat(stray_b, &status) != 0);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* Waits for so many files in the rescue folder, all or those with one text; returns how many there are. */
static int
wait_rescued(
	const char *folder,
	const char *text,
	int want)
{
	struct dirent *entry;
	DIR *directory;
	FILE *file;
	char path[900];
	char held[64];
	size_t got;
	int64_t deadline;
	int found;

	deadline = mono_ms() + 10000;
	for (;;) {
		found = 0;
		directory = opendir(folder);
		while (directory != NULL && (entry = readdir(directory)) != NULL) {
			if (entry->d_name[0] == '.')
				continue;
			(void)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
			file = fopen(path, "r");
			if (file == NULL)
				continue;
			got = fread(held, 1U, sizeof(held) - 1U, file);
			held[got] = '\0';
			(void)fclose(file);
			if (text == NULL || strcmp(held, text) == 0)
				found++;
		}
		if (directory != NULL)
			(void)closedir(directory);
		if (found == want || mono_ms() >= deadline)
			break;
		sleep_ms(50);
	}
	if (found != want)
		printf("rescued: %d files, not %d (%s)\n", found, want, text != NULL ? text : "all");
	return found;
}

/*
 * The machine stops while a change of a file is half written: the change goes
 * on as a new file named in the screen's language (Japanese here).
 */
static void
test_restored_language(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	char boot[400];
	pid_t accountd;
	int64_t deadline;
	int found;

	printf("== test_restored_language\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-lang.txt\tone", place.mount) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-lang.txt", 3, 30000) == 1);
	watch = open_watch(&place);
	CHECK(wait_phase(watch, ID_A, "idle", 60000) == 1);
	ol_watch_close(watch);

	/* A byte written and not closed, then the daemon and the machine stop. */
	CHECK(command(&child, NULL, 0U, "hold\t%s\tzq-lang.txt\tflush", place.mount) == 0);
	kill_daemon(&child);
	(void)close(child.from);
	(void)snprintf(boot, sizeof(boot), "%s/cloudsync-boot", place.runtime);
	write_text(boot, "0123456789abcdef0123456789abcdef");

	(void)setenv("CLOUD_RUN_LANG", "1", 1);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	deadline = mono_ms() + 30000;
	found = 0;
	while (found == 0 && mono_ms() < deadline) {
		found = server_has_copy("zq-lang (\xe5\xbe\xa9\xe5\x85\x83 ");
		if (found == 0)
			sleep_ms(200);
	}
	CHECK(found == 1);
	(void)unsetenv("CLOUD_RUN_LANG");
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* 1 when the service holds a file, not in the bin, whose name starts so. */
static int
server_has_copy(
	const char *start)
{
	struct mj_value *root;
	struct mj_value *items;
	struct mj_value *item;
	const char *found;
	char *text;
	int gone;
	int has;

	text = ctrl_http(graph_ctrl, "GET", "/data", NULL);
	if (text == NULL)
		return 0;
	root = NULL;
	CHECK(ol_json_parse(text, strlen(text), &root) == 0);
	free(text);
	if (root == NULL)
		return 0;
	items = ol_json_object(root, "items");
	has = 0;
	for (item = items != NULL ? items->child : NULL; item != NULL; item = item->next) {
		found = ol_json_text(item, "name");
		gone = 0;
		(void)ol_json_boolean(item, "deleted", &gone);
		if (found != NULL && gone == 0 && strncmp(found, start, strlen(start)) == 0)
			has = 1;
	}
	mj_free(root);
	return has;
}

/* Leaves a file in edit/, runs the daemon and waits for it in the folder. */
static void
rescue_stray(
	const struct place *place,
	struct child *child,
	const char *file,
	const char *folder)
{
	struct stat status;
	char stray[700];
	char restored[700];
	int64_t deadline;

	(void)snprintf(stray, sizeof(stray), "%s/.local/share/keiland/cloud/" ID_A "/edit/%s", place->home, file);
	write_text(stray, "left behind");
	(void)snprintf(restored, sizeof(restored), "%s/Documents/%s/%s", place->home, folder, file);
	start_daemon(child, place, NULL);
	wait_mounted(child, place->mount);

	/*
	 * The daemon reads the copy back before it removes the source; a stop
	 * in between drops the copy and leaves the source for the next start.
	 * Wait for both ends.
	 */
	deadline = mono_ms() + RESCUED_MS;
	while ((stat(restored, &status) != 0 || stat(stray, &status) == 0) && mono_ms() < deadline)
		sleep_ms(50);
	CHECK(stat(restored, &status) == 0 && status.st_size == 11);
	stop_daemon(child);
	CHECK(stat(stray, &status) != 0);
}

/* Time to MOUNTS and the requests of two idle minutes; built without TIME_DIV. */
static void
measure_idle(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	int64_t start;
	int64_t first;
	pid_t accountd;

	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start = mono_ms();
	start_daemon(&child, &place, NULL);
	watch = open_watch(&place);
	expect_mount(watch, ID_A, "OneDrive", place.mount);
	printf("mounted after %lld ms\n", (long long)(mono_ms() - start));
	sleep_ms(5000);
	first = server_requests(graph_ctrl);
	printf("requests in the first 5 s: %lld\n", (long long)first);
	sleep_ms(120000);
	printf("requests in the next 2 idle minutes: %lld\n", (long long)(server_requests(graph_ctrl) - first));
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/*
 * Large files going up slowly do not hold up small ones, each file goes up
 * once, and the status shows the bytes going.
 */
static void
test_parallel(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	char answer[256];
	char name[32];
	int64_t deadline;
	int64_t first;
	int64_t later;
	int arrived;
	int going;
	int i;
	struct work_sample sample;
	struct ol_work work;
	pthread_t sampler;
	int64_t before;
	int64_t started;
	int64_t spent;
	pid_t accountd;

	printf("== test_parallel\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	watch = open_watch(&place);
	CHECK(wait_phase(watch, ID_A, "idle", 60000) == 1);
	ctrl_post(graph_ctrl, "/reset", "{}");
	ctrl_post(graph_ctrl, "/plan", "{\"rules\":[{\"method\":\"PUT\",\"path\":\"^/up/\",\"count\":null,\"do\":{\"delay_ms\":2000}}]}");
	for (i = 0; i < BIG_FILES; i++) {
		send_line(&child, "fill\t%s\tzq-big%d.bin\t%d", place.mount, i, BIG_MIB);
		memset(answer, 0, sizeof(answer));
		CHECK(read_answer(&child, answer, sizeof(answer), FILL_MS) == 0);
	}

	/* Once the large ones are going, the small ones arrive while they still go. */
	deadline = mono_ms() + 30000;
	going = 0;
	while (going < BIG_FILES && mono_ms() < deadline) {
		going = delay_only_big(0);
		sleep_ms(50);
	}
	CHECK(going == BIG_FILES);
	(void)delay_only_big(1);

	/* The screens' work: the files on the way, and a percent that only grows. */
	memset(&sample, 0, sizeof(sample));
	sample.watch = open_watch(&place);
	sample.id = ID_A;
	sample.percent = -1;
	sample.highest = -1;
	started = mono_ms();
	CHECK(pthread_create(&sampler, NULL, sample_work, &sample) == 0);
	before = wait_up_all(watch, ID_A, BIG_FILES, 10000);
	CHECK(before >= BIG_FILES);
	first = status_done(watch, ID_A);
	for (i = 0; i < SMALL_FILES; i++) {
		(void)snprintf(name, sizeof(name), "zq-s%02d.txt", i);
		CHECK(command(&child, NULL, 0U, "write\t%s\t%s\tsmall", place.mount, name) == 0);
	}
	deadline = mono_ms() + 10000;
	arrived = 0;
	while (arrived < SMALL_FILES && mono_ms() < deadline) {
		(void)snprintf(name, sizeof(name), "zq-s%02d.txt", arrived);
		if (server_file(graph_ctrl, 0, name, NULL) == 1)
			arrived++;
		else
			sleep_ms(50);
	}
	CHECK(arrived == SMALL_FILES);
	CHECK(wait_up_all(watch, ID_A, before + 1, 10000) > before);
	CHECK(server_file(graph_ctrl, 0, "zq-big0.bin", NULL) == 0);
	CHECK(server_file(graph_ctrl, 0, "zq-big1.bin", NULL) == 0);
	deadline = mono_ms() + 10000;
	later = status_done(watch, ID_A);
	while (later <= first && mono_ms() < deadline) {
		sleep_ms(100);
		later = status_done(watch, ID_A);
	}
	CHECK(first >= 0);
	CHECK(later > first);

	/* The large ones arrive, and nothing went twice. */
	for (i = 0; i < BIG_FILES; i++) {
		(void)snprintf(name, sizeof(name), "zq-big%d.bin", i);
		CHECK(wait_server_file(graph_ctrl, 0, name, (int64_t)BIG_MIB * 1024 * 1024, 180000) == 1);
	}
	for (i = 0; i < SMALL_FILES; i++) {
		(void)snprintf(name, sizeof(name), "zq-s%02d.txt", i);
		CHECK(server_file(graph_ctrl, 0, name, NULL) == 1);
	}
	check_sent_once();

	/* Once all went there is no work; the statuses came a few a second. */
	deadline = mono_ms() + 10000;
	memset(&work, 0, sizeof(work));
	work.up_all = -1;
	while (mono_ms() < deadline) {
		if (status_work(watch, ID_A, &work) == 1 && work.up_all == 0)
			break;
		sleep_ms(100);
	}
	CHECK(work.up_all == 0 && work.up_percent == -1 && work.percent == -1);
	portable_atomic_store(&sample.stop, 1, PORTABLE_RELEASE);
	(void)pthread_join(sampler, NULL);
	spent = mono_ms() - started;
	printf("parallel: %u statuses in %lld ms, %u looks with files on the way, up to %d%%\n",
	       sample.changes, (long long)spent, sample.looks, sample.highest);
	CHECK(sample.looks > 0U);
	CHECK(sample.highest > 0);
	CHECK(sample.fell == 0);
	CHECK(sample.over == 0);
	CHECK((int64_t)sample.changes * 1000 <= 3 * spent);
	ol_watch_close(sample.watch);
	ctrl_post(graph_ctrl, "/plan", "{\"rules\":[]}");
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/*
 * A damaged table met while the mount is busy is not forgotten when the daemon
 * is killed: the next one still recovers, and the file without a record is
 * rescued.
 */
static void
test_damaged_wait(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	struct stat status;
	char account[600];
	char marker[700];
	char stray[700];
	char restored[700];
	char *value;
	int64_t deadline;
	pid_t accountd;

	printf("== test_damaged_wait\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	stop_daemon(&child);
	(void)snprintf(account, sizeof(account), "%s/.local/share/keiland/cloud/" ID_A, place.home);
	(void)snprintf(marker, sizeof(marker), "%s/data.db.damaged", account);
	write_text(marker, "");
	(void)snprintf(stray, sizeof(stray), "%s/edit/00000000000000d1", account);
	write_text(stray, "left behind");

	/* Waiting on the busy mount, then killed. */
	start_daemon(&child, &place, "100000");
	watch = open_watch(&place);
	CHECK(wait_phase(watch, ID_A, "waiting", 10000) == 1);
	sleep_ms(500);
	ol_watch_close(watch);
	kill_daemon(&child);
	(void)close(child.from);
	CHECK(stat(marker, &status) != 0);
	value = damaged_value(account);
	CHECK(value != NULL && strcmp(value, "1") == 0);
	free(value);

	/* The next one recovers from it and forgets it. */
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	(void)snprintf(restored, sizeof(restored), "%s/Documents/OneDrive Recovered Files/00000000000000d1", place.home);
	deadline = mono_ms() + 10000;
	while (stat(restored, &status) != 0 && mono_ms() < deadline)
		sleep_ms(50);
	CHECK(stat(restored, &status) == 0 && status.st_size == 11);
	stop_daemon(&child);
	value = damaged_value(account);
	CHECK(value == NULL);
	free(value);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/*
 * A file that could not be rescued on a full disk is once there is room, with
 * a "restored" row among the recent.
 */
static void
test_rescue_full(void)
{
	struct place place;
	struct child child;
	struct ol_watch *watch;
	struct stat status;
	char account[600];
	char stray[700];
	char restored[700];
	char *answer;
	int64_t deadline;
	int told;
	pid_t accountd;

	printf("== test_rescue_full\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	stop_daemon(&child);
	(void)snprintf(account, sizeof(account), "%s/.local/share/keiland/cloud/" ID_A, place.home);
	(void)snprintf(stray, sizeof(stray), "%s/edit/00000000000000e1", account);
	write_text(stray, "left behind");

	(void)setenv("CLOUD_RUN_FULL", "1", 1);
	start_daemon(&child, &place, NULL);
	(void)unsetenv("CLOUD_RUN_FULL");
	wait_mounted(&child, place.mount);
	(void)snprintf(restored, sizeof(restored), "%s/Documents/OneDrive Recovered Files/00000000000000e1", place.home);
	sleep_ms(1000);
	CHECK(stat(restored, &status) != 0);
	CHECK(stat(stray, &status) == 0);

	/* Room again: copied within the rescue's time, and told. */
	CHECK(command(&child, NULL, 0U, "full\t%s\t0", place.mount) == 0);
	deadline = mono_ms() + 10000;
	while (stat(restored, &status) != 0 && mono_ms() < deadline)
		sleep_ms(50);
	CHECK(stat(restored, &status) == 0 && status.st_size == 11);
	watch = open_watch(&place);
	deadline = mono_ms() + 10000;
	told = 0;
	while (told == 0 && mono_ms() < deadline) {
		answer = NULL;
		if (control(watch, CL_OP_FILES, "{\"account\":\"" ID_A "\",\"section\":\"recent\"}", &answer) == 0 && answer != NULL)
			told = strstr(answer, "\"restored\"") != NULL;
		free(answer);
		if (told == 0)
			sleep_ms(200);
	}
	CHECK(told == 1);
	CHECK(stat(stray, &status) != 0);
	ol_watch_close(watch);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/*
 * A disk short of space loses only copies no program uses: what is written
 * and not sent, and what is open, stay.
 */
static void
test_room(void)
{
	struct place place;
	struct child child;
	char account[600];
	int64_t deadline;
	int cached;
	int edits;
	int payloads;
	pid_t accountd;

	printf("== test_room\n");
	seed_graph();
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	(void)snprintf(account, sizeof(account), "%s/.local/share/keiland/cloud/" ID_A, place.home);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");
	expect_cat(&child, place.mount, "zq-b.txt", "beta");
	expect_cat(&child, place.mount, "zq-sub/zq-c.txt", "charlie");
	CHECK(command(&child, NULL, 0U, "hold\t%s\tzq-sub/zq-c.txt", place.mount) == 0);
	cut_service(graph_ctrl, 1);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-w.txt\twaiting bytes", place.mount) == 0);
	sleep_ms(1000);
	cached = cache_files(account, "cache");
	edits = cache_files(account, "edit");
	payloads = cache_files(account, "payload");
	CHECK(cached >= 3);
	CHECK(edits + payloads >= 1);

	/* Short of space: the copies not in use go, the rest stays. */
	CHECK(command(&child, NULL, 0U, "low\t%s\t1", place.mount) == 0);
	deadline = mono_ms() + 15000;
	while (cache_files(account, "cache") > cached - 2 && mono_ms() < deadline)
		sleep_ms(200);
	CHECK(cache_files(account, "cache") <= cached - 2);
	CHECK(cache_files(account, "cache") >= 1);
	CHECK(cache_files(account, "edit") == edits);
	CHECK(cache_files(account, "payload") == payloads);
	CHECK(command(&child, NULL, 0U, "low\t%s\t0", place.mount) == 0);

	/* The waiting bytes reach the service (after the wait a cut call sets), and a dropped copy comes again. */
	cut_service(graph_ctrl, 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-w.txt", 13, 90000) == 1);
	expect_cat(&child, place.mount, "zq-a.txt", "alpha");
	CHECK(command(&child, NULL, 0U, "drop\t%s", place.mount) == 0);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}

/* The bytes done an account's status shows; -1 without the account. */
static int64_t
status_done(
	struct ol_watch *watch,
	const char *id)
{
	struct ol_status status;
	size_t at;

	(void)ol_watch_get(watch, 0U, &status);
	for (at = 0U; status.running != 0 && at < status.count; at++) {
		if (strcmp(status.accounts[at].id, id) == 0)
			return status.accounts[at].done;
	}
	return -1;
}

/* The work the daemon's status tells of an account; 1 when the account is in it. */
static int
status_work(
	struct ol_watch *watch,
	const char *id,
	struct ol_work *work)
{
	struct ol_status status;
	size_t at;

	(void)ol_watch_get(watch, 0U, &status);
	for (at = 0U; status.running != 0 && at < status.count; at++) {
		if (strcmp(status.accounts[at].id, id) == 0) {
			*work = status.accounts[at].work;
			return 1;
		}
	}
	return 0;
}

/* Reads the status every 100 ms until told to stop, following the sends' percent. */
static void *
sample_work(
	void *argument)
{
	struct work_sample *sample;
	struct ol_status status;
	const struct ol_work *work;
	size_t at;
	int stop;
	int changed;

	sample = argument;
	for (;;) {
		stop = portable_atomic_load(&sample->stop, PORTABLE_ACQUIRE);
		if (stop != 0)
			break;
		changed = ol_watch_get(sample->watch, 0U, &status);
		if (changed == 1)
			sample->changes++;
		for (at = 0U; status.running != 0 && at < status.count; at++) {
			if (strcmp(status.accounts[at].id, sample->id) != 0)
				continue;
			work = &status.accounts[at].work;
			if (work->up_all == 0) {
				/* The batch ended; the next one starts over. */
				sample->percent = -1;
				continue;
			}
			sample->looks++;
			if (work->up_percent > 99)
				sample->over = 1;
			if (work->up_percent < sample->percent)
				sample->fell = 1;
			else
				sample->percent = work->up_percent;
			if (work->up_percent > sample->highest)
				sample->highest = work->up_percent;
		}
		sleep_ms(100);
	}

	return NULL;
}

/* Waits until at least that many files are being sent; what was last told. */
static int64_t
wait_up_all(
	struct ol_watch *watch,
	const char *id,
	int64_t at_least,
	int timeout_ms)
{
	struct ol_work work;
	int64_t deadline;
	int64_t told;
	int found;

	deadline = mono_ms() + timeout_ms;
	told = 0;
	while (mono_ms() < deadline) {
		found = status_work(watch, id, &work);
		if (found == 1) {
			told = work.up_all;
			if (told >= at_least)
				break;
		}
		sleep_ms(50);
	}

	return told;
}

/*
 * How many uploads are going (their sessions are the only ones so far); with
 * set, only they stay slow from now on.
 */
static int
delay_only_big(
	int set)
{
	struct mj_value *root;
	struct mj_value *counts;
	struct mj_value *entry;
	char plan[1024];
	char *text;
	size_t used;
	int found;

	text = ctrl_http(graph_ctrl, "GET", "/stats", NULL);
	if (text == NULL)
		return 0;
	root = NULL;
	CHECK(ol_json_parse(text, strlen(text), &root) == 0);
	free(text);
	if (root == NULL)
		return 0;
	counts = ol_json_object(root, "counts");
	found = 0;
	used = (size_t)snprintf(plan, sizeof(plan), "{\"rules\":[");
	for (entry = counts != NULL ? counts->child : NULL; entry != NULL; entry = entry->next) {
		if (entry->key == NULL || strncmp(entry->key, "PUT /up/", 8U) != 0 || used >= sizeof(plan))
			continue;
		used += (size_t)snprintf(plan + used, sizeof(plan) - used,
					 "%s{\"method\":\"PUT\",\"path\":\"^%s$\",\"count\":null,\"do\":{\"delay_ms\":2000}}",
					 found != 0 ? "," : "", entry->key + 4);
		found++;
	}
	mj_free(root);
	if (set != 0 && used < sizeof(plan)) {
		(void)snprintf(plan + used, sizeof(plan) - used, "]}");
		ctrl_post(graph_ctrl, "/plan", plan);
	}
	return found;
}

/* Each file was given one upload session: none went up twice. */
static void
check_sent_once(void)
{
	struct mj_value *root;
	struct mj_value *counts;
	struct mj_value *entry;
	char *text;
	int sessions;
	int twice;

	text = ctrl_http(graph_ctrl, "GET", "/stats", NULL);
	CHECK(text != NULL);
	if (text == NULL)
		return;
	root = NULL;
	CHECK(ol_json_parse(text, strlen(text), &root) == 0);
	free(text);
	if (root == NULL)
		return;
	counts = ol_json_object(root, "counts");
	sessions = 0;
	twice = 0;
	for (entry = counts != NULL ? counts->child : NULL; entry != NULL; entry = entry->next) {
		if (entry->key == NULL || entry->text == NULL || strstr(entry->key, "createUploadSession") == NULL)
			continue;
		sessions++;
		if (atoi(entry->text) != 1)
			twice++;
	}
	mj_free(root);
	CHECK(sessions == SMALL_FILES + BIG_FILES);
	CHECK(twice == 0);
}

/* The table's k/damaged, malloc'd, or NULL when it is not there. */
static char *
damaged_value(
	const char *account)
{
	struct ol_db *db;
	unsigned damaged;
	void *value;
	size_t length;
	char path[700];
	int error;

	(void)snprintf(path, sizeof(path), "%s/data.db", account);
	db = NULL;
	damaged = 0U;
	error = ol_db_open(path, 0U, &db, &damaged);
	CHECK(error == 0);
	if (error != 0)
		return NULL;
	value = NULL;
	length = 0U;
	error = ol_db_get(db, "k/damaged", &value, &length);
	CHECK(error == 0 || error == ENOENT);
	ol_db_close(db);
	return error == 0 ? value : NULL;
}

/* The regular files of one of the store's folders. */
static int
cache_files(
	const char *account,
	const char *folder)
{
	struct dirent *entry;
	struct stat status;
	char path[700];
	char file[1024];
	DIR *directory;
	int count;

	(void)snprintf(path, sizeof(path), "%s/%s", account, folder);
	directory = opendir(path);
	if (directory == NULL)
		return 0;
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		(void)snprintf(file, sizeof(file), "%s/%s", path, entry->d_name);
		if (lstat(file, &status) == 0 && S_ISREG(status.st_mode))
			count++;
	}
	(void)closedir(directory);
	return count;
}

/* The number a program gets for a path; 0 when it cannot. */
static uint64_t
node_of(
	struct child *child,
	const char *mount,
	const char *path)
{
	char answer[LINE_ROOM];
	int error;

	error = command(child, answer, sizeof(answer), "node\t%s\t%s", mount, path);
	if (error != 0)
		return 0;
	return strtoull(answer, NULL, 10);
}

/* GETATTR of a number until it answers want, or ten seconds pass; the last answer. */
static int
getattr_wait(
	struct child *child,
	const char *mount,
	uint64_t node,
	int want)
{
	int64_t deadline;
	int error;

	deadline = mono_ms() + 10000;
	for (;;) {
		error = command(child, NULL, 0U, "getattr\t%s\t%llu", mount, (unsigned long long)node);
		if (error == want || mono_ms() >= deadline)
			break;
		sleep_ms(50);
	}
	if (error != want)
		printf("getattr: error %d, want %d\n", error, want);
	return error;
}

/*
 * A program's working directory in the mount: the numbers of folders go on
 * naming the same folders after the daemon is killed and another starts.
 */
static void
test_numbers(void)
{
	struct place place;
	struct child child;
	uint64_t a;
	uint64_t b;
	uint64_t made;
	uint64_t found;
	pid_t accountd;

	printf("== test_numbers\n");
	seed_graph();
	ctrl_post(graph_ctrl, "/change", "{\"op\":\"put\",\"id\":\"DA\",\"parent\":\"R1\",\"name\":\"zq-A\",\"kind\":\"folder\"}");
	ctrl_post(graph_ctrl, "/change", "{\"op\":\"put\",\"id\":\"DB\",\"parent\":\"DA\",\"name\":\"zq-B\",\"kind\":\"folder\"}");
	ctrl_post(graph_ctrl, "/change", "{\"op\":\"put\",\"id\":\"FA\",\"parent\":\"DA\",\"name\":\"zq-in.txt\",\"content\":\"inside\"}");
	make_place(&place, "OneDrive", ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n");
	accountd = start_accountd(&place);
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);

	/* Folders from the service, and one made here and sent. */
	expect_cat(&child, place.mount, "zq-A/zq-in.txt", "inside");
	a = node_of(&child, place.mount, "zq-A");
	b = node_of(&child, place.mount, "zq-A/zq-B");
	CHECK(a != 0U && b != 0U);
	CHECK(command(&child, NULL, 0U, "mkdir\t%s\tzq-M", place.mount) == 0);
	made = node_of(&child, place.mount, "zq-M");
	CHECK(made != 0U);
	CHECK(command(&child, NULL, 0U, "write\t%s\tzq-M/zq-m.txt\tm", place.mount) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-m.txt", 1, 20000) == 1);
	sleep_ms(500);
	kill_daemon(&child);
	(void)close(child.from);

	/* The next daemon answers the same numbers before anything is looked up. */
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	CHECK(getattr_wait(&child, place.mount, b, 0) == 0);
	CHECK(getattr_wait(&child, place.mount, a, 0) == 0);
	CHECK(getattr_wait(&child, place.mount, made, 0) == 0);
	found = node_of(&child, place.mount, "zq-A/zq-B");
	CHECK(found == b);
	found = node_of(&child, place.mount, "zq-A");
	CHECK(found == a);
	found = node_of(&child, place.mount, "zq-M");
	CHECK(found == made);
	kill_daemon(&child);
	(void)close(child.from);

	/* While no daemon runs, one folder is removed and one renamed at the service. */
	ctrl_post(graph_ctrl, "/change", "{\"op\":\"delete\",\"id\":\"DB\"}");
	ctrl_post(graph_ctrl, "/change", "{\"op\":\"move\",\"id\":\"DA\",\"name\":\"zq-A2\"}");
	start_daemon(&child, &place, NULL);
	wait_mounted(&child, place.mount);
	expect_cat(&child, place.mount, "zq-A2/zq-in.txt", "inside");
	CHECK(getattr_wait(&child, place.mount, b, ESTALE) == ESTALE);
	CHECK(getattr_wait(&child, place.mount, a, 0) == 0);
	found = node_of(&child, place.mount, "zq-A2");
	CHECK(found == a);
	stop_daemon(&child);
	(void)kill(accountd, SIGTERM);
	(void)waitpid(accountd, NULL, 0);
}
