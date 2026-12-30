/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the writing side of cloudsync's mount: programs write through
 * a kernel (tests/cloud-kernel-fake.[ch]), the daemon is killed or cut off,
 * and what reaches the service (tests/cloud-remote-model.[ch]) is compared
 * with what the programs were told was written.
 *
 * Every expected value is worked out by hand from the rules, not taken from
 * what the code printed.
 */

#include "tests/cloud-kernel-fake.h"
#include "tests/cloud-remote-model.h"
#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/fetch.h"
#include "userland/desktop/cloudsync/mount.h"
#include "userland/desktop/cloudsync/mount-internal.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/tls.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

/* The monotonic clock of the tests runs ahead by what a test has added. */
static pthread_mutex_t clock_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t clock_ahead;

/* Where a child is killed: at the tag, after it was passed skip times. */
static char stop_tag[64];
static int stop_skip;
static const char *test_boot = "boot1";	/* another: the machine went down since */

/* link() fails with this while it is not 0. */
static int link_error;

/* A hash that waits while slow is set, unless it is cancelled. */
static int slow_hash;
static int slow_hashes;
static void (*real_hash)(int descriptor, uint64_t size, struct ol_cancel *cancel, char version[513], char sha256[65], int *error);

/*
 * One account with its database, queue and store, as the program starts them.
 */
struct env {
	char dir[512];
	struct ol_db *db;
	struct cl_account *account;
	struct ol_queue *queue;
	struct cl_store *store;
	struct cl_store_options options;
	struct cl_mount *mount;
	struct userfs_session *session;
	struct cl_fetch *fetch;
};

static int64_t test_mono(void);
static void test_advance(int64_t delta_ms);
static void advance_settles(struct env *env, int64_t delta_ms);
static void test_hash(int descriptor, uint64_t size, struct ol_cancel *cancel, char version[513], char sha256[65], int *error);
static void env_open(struct env *env, const char *base, const char *name, struct cl_model *model);
static void env_close(struct env *env);
static void env_kill(struct env *env);
static void env_round(struct env *env);
static void send_changes(struct env *env);
static int unsettled(struct env *env);
static void wait_settled(struct env *env);
static void wait_writes(struct env *env, unsigned left);
static void wait_hashing(int count);
static void expect_size(struct env *env, const char *path, uint64_t size);
static void expect_time(struct env *env, const char *path, int64_t modified);
static void expect_model(struct cl_model *model, const char *parent, const char *name, const char *want);
static void program_write(struct env *env, const char *path, uint32_t flags, uint64_t offset, const char *bytes);
static void program_create(struct env *env, const char *path, const char *bytes);
static void expect_file(struct env *env, const char *path, const char *want);
static void test_written_while_dead(const char *base);
static void test_appended_while_sending(const char *base);
static void test_opened_while_finishing(const char *base);
static void test_settle_thread_waits(const char *base);
static void test_settle_fails(const char *base);
static void test_truncate(const char *base);
static void test_set_time(const char *base);
static void send_once(struct env *env);
static void expect_gone(struct env *env, const char *path);
static void test_names(const char *base);
static void test_unlinked_then_written(const char *base);
static void test_made_but_unsure_then_removed(const char *base);
static void test_renamed_while_open(const char *base);
static size_t live_at_root(struct cl_model *model);
static void expect_content(struct cl_model *model, const char *id, const char *want);
static void test_saved_by_rename(const char *base);
static void test_replaced_and_moved_on(const char *base);
static void test_killed_after_the_move(const char *base);
static void test_killed_between_name_and_move(const char *base);
static void test_renamed_before_the_close(const char *base);
static void test_folder_over_empty_folder(const char *base);
static void test_two_writers_after_rename(const char *base);
static void test_killed_in_rename(const char *base);
static void scenario(struct env *env, int acks);
static void ack(int acks, const char *name, const char *bytes);
static void check_after_kill(const char *base, const char *name, struct cl_model *model, const char *acks);
static void check_after_power(const char *base, const char *name, struct cl_model *model, const char *acks);
static void test_each_line_killed(const char *base);
static void test_power_lost_while_writing(const char *base);
static void test_saved_by_rename_again(const char *base);
static void test_replaced_thing_goes_up(const char *base);
static void test_two_writers_after_change_there(const char *base);
static void test_opened_after_failed_finish(const char *base);
static void test_crossed_writes(const char *base);
static void test_moved_out(const char *base);
static void test_moved_in(const char *base);
static void test_disk_full_modify(const char *base);
static void test_names_swapped(const char *base);
static void test_unpacked(const char *base);
static void test_times_stay(const char *base);
static void test_number_kept(const char *base);
static void test_changed_there_while_waiting(const char *base);
static void test_numbers_after_restart(const char *base);
static void test_removed_after_rename(const char *base);
static void test_known_after_listed(const char *base);
static void test_changed_while_stored(const char *base);
static void test_random_programs(const char *base);
static size_t restored_copies(struct cl_model *model, const char *want);
static void send_and_round(struct env *env);

/* The test clock the account runs by. */
static int64_t
test_mono(void)
{
	struct timespec now;
	int64_t ahead;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	(void)pthread_mutex_lock(&clock_lock);
	ahead = clock_ahead;
	(void)pthread_mutex_unlock(&clock_lock);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 + ahead;
}

static void
test_advance(
	int64_t delta_ms)
{
	(void)pthread_mutex_lock(&clock_lock);
	clock_ahead += delta_ms;
	(void)pthread_mutex_unlock(&clock_lock);
}

/*
 * Moves the account's clock while the settling thread sleeps, and wakes it to
 * look at its times again: a real clock does not jump.
 */
static void
advance_settles(
	struct env *env,
	int64_t delta_ms)
{
	test_advance(delta_ms);
	(void)pthread_mutex_lock(&env->mount->lock);
	(void)pthread_cond_broadcast(&env->mount->settle_work);
	(void)pthread_mutex_unlock(&env->mount->lock);
}

/* The mount's hash, after waiting while slow_hash is set. */
static void
test_hash(
	int descriptor,
	uint64_t size,
	struct ol_cancel *cancel,
	char version[513],
	char sha256[65],
	int *error)
{
	int tries;
	int slow;

	(void)pthread_mutex_lock(&clock_lock);
	slow = slow_hash;
	if (slow != 0)
		slow_hashes++;
	(void)pthread_mutex_unlock(&clock_lock);
	for (tries = 0; slow != 0 && tries < 6000; tries++) {
		if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
			*error = ECANCELED;
			return;
		}
		(void)usleep(10000U);
		(void)pthread_mutex_lock(&clock_lock);
		slow = slow_hash;
		(void)pthread_mutex_unlock(&clock_lock);
	}
	real_hash(descriptor, size, cancel, version, sha256, error);
}

static void
set_slow(
	int slow)
{
	(void)pthread_mutex_lock(&clock_lock);
	slow_hash = slow;
	slow_hashes = 0;
	(void)pthread_mutex_unlock(&clock_lock);
}

/* Waits until that many hashes wait. */
static void
wait_hashing(
	int count)
{
	int tries;
	int now;

	for (tries = 0; tries < 1000; tries++) {
		(void)pthread_mutex_lock(&clock_lock);
		now = slow_hashes;
		(void)pthread_mutex_unlock(&clock_lock);
		if (now >= count)
			return;
		(void)usleep(10000U);
	}
	CHECK(0 && "no hash began");
}

/* The store's test hooks: a child is killed where a test says. */
void
cl_store_test_stop_hook(
	const char *tag)
{
	if (stop_tag[0] == '\0' || strcmp(stop_tag, tag) != 0)
		return;
	if (stop_skip > 0) {
		stop_skip--;
		return;
	}
	(void)raise(SIGKILL);
}

int
cl_store_test_fsync(
	int fd)
{
	return fsync(fd);
}

int
cl_store_test_link(
	const char *oldpath,
	const char *newpath)
{
	int error;

	(void)pthread_mutex_lock(&clock_lock);
	error = link_error;
	(void)pthread_mutex_unlock(&clock_lock);
	if (error != 0) {
		errno = error;
		return -1;
	}
	return link(oldpath, newpath);
}

static void
set_link_error(
	int error)
{
	(void)pthread_mutex_lock(&clock_lock);
	link_error = error;
	(void)pthread_mutex_unlock(&clock_lock);
}

int
cl_store_test_rename(
	const char *oldpath,
	const char *newpath)
{
	return rename(oldpath, newpath);
}

int
cl_store_test_unlink(
	const char *path)
{
	return unlink(path);
}

int
cl_store_test_statvfs(
	const char *path,
	struct statvfs *buf)
{
	return statvfs(path, buf);
}

ssize_t
cl_store_test_write(
	int fd,
	const void *buf,
	size_t count)
{
	return write(fd, buf, count);
}

void
cl_engine_test_stop_hook(
	const char *tag)
{
	(void)tag;
}

/* How often the settling thread went to sleep. */
static unsigned settle_sleeps;

/* The mount's test hook: the same kill, and the count of the sleeps. */
void
cl_mount_test_stop_hook(
	const char *tag)
{
	if (strcmp(tag, "settle-wait") == 0) {
		(void)__atomic_add_fetch(&settle_sleeps, 1U, __ATOMIC_SEQ_CST);
		return;
	}
	cl_store_test_stop_hook(tag);
}

int
cl_engine_test_fail_hook(
	const char *tag)
{
	(void)tag;
	return 0;
}

/*
 * Opens an account over a directory, new or left by an earlier run, as the
 * program starts it: recovery, the mount served, then the unfinished writes.
 */
static void
env_open(
	struct env *env,
	const char *base,
	const char *name,
	struct cl_model *model)
{
	struct cl_account_options options;
	struct userfs_options session_options;
	struct cl_fetch_options fetch_options;
	char path[1024];
	char rescue[1024];
	char database[1024];
	unsigned damaged;

	memset(env, 0, sizeof(*env));
	(void)snprintf(env->dir, sizeof(env->dir), "%s/%s", base, name);
	(void)mkdir(env->dir, 0700);
	(void)snprintf(path, sizeof(path), "%s/incoming", env->dir);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/payload", env->dir);
	(void)mkdir(path, 0700);
	(void)snprintf(rescue, sizeof(rescue), "%s/rescue", env->dir);
	(void)mkdir(rescue, 0700);

	(void)snprintf(database, sizeof(database), "%s/data.db", env->dir);
	damaged = 0U;
	CHECK(ol_db_open(database, OL_DB_WRITE, &env->db, &damaged) == 0);
	memset(&options, 0, sizeof(options));
	options.db = env->db;
	options.directory = env->dir;
	options.remote = &model->vtable;
	options.remote_ctx = model;
	options.root_id = model->root_id;
	options.now_mono = test_mono;
	model->advance_clock = test_advance;
	CHECK(cl_account_open(&options, &env->account) == 0);
	CHECK(cl_mount_new(env->account, &env->mount) == 0);
	CHECK(ol_queue_open(env->db, env->dir, damaged, cl_engine_queue_ops(), env->account, &env->queue) == 0);

	env->options.db = env->db;
	env->options.directory = env->dir;
	env->options.rescue = rescue;
	env->options.boot = test_boot;
	env->options.damaged = damaged;
	cl_mount_store_options(env->account, &env->options);
	real_hash = env->options.hash;
	env->options.hash = test_hash;
	CHECK(cl_store_open(&env->options, &env->store) == 0);
	CHECK(cl_store_recover(env->store, cl_mount_restored, env->mount) == 0);
	CHECK(cl_account_attach(env->account, env->queue, env->store) == 0);

	memset(&session_options, 0, sizeof(session_options));
	session_options.directory = env->dir;
	session_options.name = "cloud";
	CHECK(userfs_session_open(&session_options, cl_mount_operations(), env->mount, &env->session) == 0);
	memset(&fetch_options, 0, sizeof(fetch_options));
	fetch_options.mount = env->mount;
	CHECK(cl_fetch_open(&fetch_options, &env->fetch) == 0);
	cl_mount_serving(env->mount, env->session, env->fetch);
	fake_run(env->session);
	cl_mount_settle_all(env->mount);
}

/* Closes an account. */
static void
env_close(
	struct env *env)
{
	cl_account_stop(env->account);
	fake_halt(env->session);
	cl_fetch_close(env->fetch);
	cl_mount_free(env->mount);
	userfs_session_close(env->session);
	cl_account_close(env->account);
	cl_store_close(env->store);
	ol_queue_close(env->queue);
	ol_db_close(env->db);
}

/*
 * The daemon dies.  The programs keep their files; the session is closed by
 * the test once they have closed them.
 */
static void
env_kill(
	struct env *env)
{
	cl_account_stop(env->account);
	fake_kill(env->session);
	cl_fetch_close(env->fetch);
	cl_mount_free(env->mount);
	cl_account_close(env->account);
	cl_store_close(env->store);
	ol_queue_close(env->queue);
	ol_db_close(env->db);
}

/* Brings the service's items into the tree. */
static void
env_round(
	struct env *env)
{
	struct ol_outcome outcome;
	int again;

	do {
		memset(&outcome, 0, sizeof(outcome));
		again = 0;
		CHECK(cl_engine_round(env->account, NULL, &again, &outcome) == 0);
		CHECK(outcome.kind == OL_DONE);
		ol_outcome_clear(&outcome);
	} while (again != 0);
}


/* Sends what waits, without the queue's waiting between tries. */
static void
send_changes(
	struct env *env)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_batch *batch;
	struct ol_change change;
	int64_t next_time;
	int has_cursor;
	int unreadable;
	int dirty;
	int again;

	do {
		test_advance(15000LL);
		ol_queue_lock(env->queue);
		CHECK(ol_batch_new(&batch) == 0);
		has_cursor = 0;
		dirty = 0;
		while (ol_db_next(env->db, "q/", has_cursor != 0 ? cursor : NULL, key, sizeof(key)) == 0) {
			(void)snprintf(cursor, sizeof(cursor), "%s", key);
			has_cursor = 1;
			memset(&change, 0, sizeof(change));
			unreadable = 0;
			if (ol_queue_db_read_change(env->db, key, &change, &unreadable) == 0 && unreadable == 0 &&
			    change.state == OL_CHANGE_WAITING && change.next_time > 0) {
				change.next_time = 0;
				CHECK(ol_queue_db_put_change(batch, &change) == 0);
				dirty = 1;
			}
			ol_change_clear(&change);
		}
		if (dirty != 0) {
			CHECK(ol_db_commit(env->db, batch) == 0);
			ol_queue_note_db_commit_locked(env->queue);
		}
		ol_batch_free(batch);
		ol_queue_unlock(env->queue);
		next_time = 0;
		again = 0;
		CHECK(cl_engine_sender_step(env->account, NULL, &next_time, &again) == 0);
	} while (again != 0);
}

/* Reports 1 while a write is recorded and not settled. */
static int
unsettled(
	struct env *env)
{
	char key[OL_DB_KEY_MAX + 1U];

	return ol_db_next(env->db, "k/w/", NULL, key, sizeof(key)) == 0 && strncmp(key, "k/w/", 4U) == 0;
}

/* Waits, five seconds at most, until only left writes are not settled. */
static void
wait_writes(
	struct env *env,
	unsigned left)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	char key[OL_DB_KEY_MAX + 1U];
	const char *after;
	unsigned count;
	int tries;

	for (tries = 0; tries < 500; tries++) {
		count = 0U;
		after = NULL;
		while (ol_db_next(env->db, "k/w/", after, key, sizeof(key)) == 0 && strncmp(key, "k/w/", 4U) == 0) {
			(void)snprintf(cursor, sizeof(cursor), "%s", key);
			after = cursor;
			count++;
		}
		if (count <= left)
			return;
		(void)usleep(10000U);
	}
	CHECK(0 && "a write was not settled");
}

static void
wait_settled(
	struct env *env)
{
	wait_writes(env, 0U);
}

static void
expect_size(
	struct env *env,
	const char *path,
	uint64_t size)
{
	struct userfs_attr attr;
	int error;

	error = fake_stat(env->session, path, &attr);
	if (error != 0) {
		fprintf(stderr, "stat %s: %s\n", path, strerror(error));
		exit(1);
	}
	if (attr.size != size) {
		fprintf(stderr, "stat %s: size %llu, not %llu\n", path, (unsigned long long)attr.size, (unsigned long long)size);
		exit(1);
	}
}

static void
expect_time(
	struct env *env,
	const char *path,
	int64_t modified)
{
	struct userfs_attr attr;
	int error;

	error = fake_stat(env->session, path, &attr);
	if (error != 0) {
		fprintf(stderr, "stat %s: %s\n", path, strerror(error));
		exit(1);
	}
	if (attr.mtime != modified) {
		fprintf(stderr, "stat %s: mtime %lld, not %lld\n", path, (long long)attr.mtime, (long long)modified);
		exit(1);
	}
}

/* One live file of the name, with these bytes. */
static void
expect_model(
	struct cl_model *model,
	const char *parent,
	const char *name,
	const char *want)
{
	struct cl_model_item item;
	size_t count;

	count = cl_model_count_live(model, parent, name);
	if (count != 1U) {
		fprintf(stderr, "model %s: %zu live\n", name, count);
		exit(1);
	}
	CHECK(cl_model_find_live(model, parent, name, &item) == 0);
	if (item.len != strlen(want) || memcmp(item.bytes, want, item.len) != 0) {
		fprintf(stderr, "model %s: \"%.*s\", not \"%s\"\n", name, (int)item.len, (const char *)item.bytes, want);
		exit(1);
	}
	free(item.bytes);
}

/* A program opens, writes at offset and closes. */
static void
program_write(
	struct env *env,
	const char *path,
	uint32_t flags,
	uint64_t offset,
	const char *bytes)
{
	struct fake_file *file;

	CHECK(fake_open(env->session, path, flags, &file) == 0);
	CHECK(fake_write(file, offset, bytes, strlen(bytes)) == 0);
	fake_close(file);
}

static void
program_create(
	struct env *env,
	const char *path,
	const char *bytes)
{
	struct fake_file *file;

	CHECK(fake_create(env->session, path, &file) == 0);
	CHECK(fake_write(file, 0U, bytes, strlen(bytes)) == 0);
	fake_close(file);
}

/* A program reads the whole file. */
static void
expect_file(
	struct env *env,
	const char *path,
	const char *want)
{
	struct fake_file *file;
	char bytes[512];
	size_t got;
	int error;

	error = fake_open(env->session, path, 0U, &file);
	if (error != 0) {
		fprintf(stderr, "open %s: %s\n", path, strerror(error));
		exit(1);
	}
	got = 0U;
	CHECK(fake_read(file, 0U, bytes, sizeof(bytes), &got) == 0);
	if (got != strlen(want) || memcmp(bytes, want, got) != 0) {
		fprintf(stderr, "read %s: \"%.*s\", not \"%s\"\n", path, (int)got, bytes, want);
		exit(1);
	}
	fake_close(file);
}

/*
 * The daemon dies while programs write; they write on and close.  The next
 * daemon settles what is in edit/, and every byte arrives once.
 */
static void
test_written_while_dead(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct env next;
	struct fake_file *made;
	struct fake_file *changed;
	struct fake_file *mapped;
	char id[128];
	char map_id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "w.txt", "remote", 6U, 1000, id) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "m.txt", "mapped", 6U, 1000, map_id) == 0);
	env_open(&env, base, "dead", &model);
	env_round(&env);

	CHECK(fake_create(env.session, "n.txt", &made) == 0);
	CHECK(fake_write(made, 0U, "first ", 6U) == 0);
	fake_flush(made);
	CHECK(fake_open(env.session, "w.txt", 0U, &changed) == 0);
	CHECK(fake_write(changed, 0U, "local", 5U) == 0);
	CHECK(fake_open(env.session, "m.txt", 0U, &mapped) == 0);
	CHECK(fake_write(mapped, 0U, "M", 1U) == 0);
	env_kill(&env);

	/* The programs know nothing of it. */
	CHECK(fake_write(made, 6U, "second", 6U) == 0);
	fake_flush(made);
	CHECK(fake_write(changed, 5U, "!!", 2U) == 0);
	fake_close(changed);
	CHECK(fake_write(mapped, 6U, "+", 1U) == 0);
	fake_close(made);
	fake_close(mapped);
	userfs_session_close(env.session);

	env_open(&next, base, "dead", &model);
	wait_settled(&next);
	send_changes(&next);
	env_round(&next);
	expect_model(&model, model.root_id, "n.txt", "first second");
	expect_model(&model, model.root_id, "w.txt", "local!!");
	expect_model(&model, model.root_id, "m.txt", "Mapped+");
	expect_size(&next, "n.txt", 12U);
	expect_file(&next, "w.txt", "local!!");
	env_close(&next);
	cl_model_destroy(&model);
}

/*
 * Bytes appended while the earlier bytes still wait or go: the service gets
 * them one after the other, and never a copy beside.
 */
static void
test_appended_while_sending(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	char id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "a.txt", "one", 3U, 1000, id) == 0);
	env_open(&env, base, "appended", &model);
	env_round(&env);

	program_write(&env, "a.txt", 0U, 3U, "two");
	expect_size(&env, "a.txt", 6U);
	wait_settled(&env);
	expect_size(&env, "a.txt", 6U);

	/* Open again before anything went; the earlier bytes go first. */
	CHECK(fake_open(env.session, "a.txt", 0U, &file) == 0);
	CHECK(fake_write(file, 6U, "three", 5U) == 0);
	send_changes(&env);
	expect_model(&model, model.root_id, "a.txt", "onetwo");
	fake_close(file);
	wait_settled(&env);
	send_changes(&env);
	expect_model(&model, model.root_id, "a.txt", "onetwothree");
	env_round(&env);
	expect_size(&env, "a.txt", 11U);
	expect_file(&env, "a.txt", "onetwothree");
	CHECK(model.make_count == 0U);
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * An OPEN while the write is being settled cancels the settle and takes the
 * same file; the stat meanwhile is the write's.
 */
static void
test_opened_while_finishing(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	char id[128];
	char bytes[64];
	size_t got;

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "f.txt", "old", 3U, 1000, id) == 0);
	env_open(&env, base, "finishing", &model);
	env_round(&env);

	set_slow(1);
	program_write(&env, "f.txt", 0U, 0U, "written");
	expect_size(&env, "f.txt", 7U);
	wait_hashing(1);
	expect_size(&env, "f.txt", 7U);
	CHECK(fake_open(env.session, "f.txt", 0U, &file) == 0);
	CHECK(fake_present(file) == 1);
	got = 0U;
	CHECK(fake_read(file, 0U, bytes, sizeof(bytes), &got) == 0);
	CHECK(got == 7U && memcmp(bytes, "written", 7U) == 0);
	CHECK(fake_write(file, 7U, " more", 5U) == 0);
	set_slow(0);
	fake_close(file);
	wait_settled(&env);
	expect_size(&env, "f.txt", 12U);
	send_changes(&env);
	expect_model(&model, model.root_id, "f.txt", "written more");
	CHECK(model.content_count == 1U);
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * A settle that fails keeps the write: the program still sees its bytes, an
 * OPEN that truncates answers ENOSPC, and after five minutes it goes.
 */
/*
 * The settling thread sleeps until there is work: with nothing waiting it
 * does not wake, and every way work comes wakes it, also the one that comes
 * due by itself.
 */
static void
test_settle_thread_waits(
	const char *base)
{
	struct cl_model model;
	struct env env;
	unsigned sleeps;
	char id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "f.txt", "old", 3U, 1000, id) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "g.txt", "old", 3U, 1000, id) == 0);
	env_open(&env, base, "waits", &model);
	env_round(&env);

	/* Idle: it went to sleep once and stays there. */
	(void)usleep(100000U);
	sleeps = __atomic_load_n(&settle_sleeps, __ATOMIC_SEQ_CST);
	CHECK(sleeps > 0U);
	(void)usleep(700000U);
	CHECK(__atomic_load_n(&settle_sleeps, __ATOMIC_SEQ_CST) == sleeps);

	/* A close wakes it. */
	program_write(&env, "f.txt", 0U, 0U, "new");
	wait_settled(&env);

	/* One that failed is tried when another went, without its five minutes. */
	set_link_error(ENOSPC);
	program_write(&env, "f.txt", 0U, 0U, "NEW");
	(void)usleep(100000U);
	CHECK(unsettled(&env) != 0);
	set_link_error(0);
	program_write(&env, "g.txt", 0U, 0U, "other");
	wait_settled(&env);

	/* And one comes due by itself: a second before its time, and no signal then. */
	set_link_error(ENOSPC);
	program_write(&env, "f.txt", 0U, 0U, "due");
	(void)usleep(100000U);
	CHECK(unsettled(&env) != 0);
	set_link_error(0);
	advance_settles(&env, 299000LL);
	(void)usleep(100000U);
	CHECK(unsettled(&env) != 0);
	wait_settled(&env);

	env_close(&env);
	cl_model_destroy(&model);
}

static void
test_settle_fails(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	char id[128];
	int tries;

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "f.txt", "old", 3U, 1000, id) == 0);
	env_open(&env, base, "fails", &model);
	env_round(&env);

	set_link_error(ENOSPC);
	program_write(&env, "f.txt", 0U, 0U, "full disk");
	expect_size(&env, "f.txt", 9U);
	for (tries = 0; tries < 20; tries++) {
		(void)usleep(10000U);
		expect_size(&env, "f.txt", 9U);
	}
	CHECK(unsettled(&env) != 0);
	CHECK(fake_open(env.session, "f.txt", USERFS_OPEN_TRUNCATE, &file) == ENOSPC);
	expect_file(&env, "f.txt", "full disk");
	set_link_error(0);
	advance_settles(&env, 301000LL);
	wait_settled(&env);
	expect_size(&env, "f.txt", 9U);
	send_changes(&env);
	expect_model(&model, model.root_id, "f.txt", "full disk");
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * O_TRUNC: the new bytes replace the old at the service; an earlier write not
 * settled is settled first; a file emptied and closed is sent empty.
 */
static void
test_truncate(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	struct fake_file *other;
	char id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "t.txt", "old bytes", 9U, 1000, id) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "e.txt", "emptied", 7U, 1000, id) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "l.txt", "live", 4U, 1000, id) == 0);
	env_open(&env, base, "truncate", &model);
	env_round(&env);

	program_write(&env, "t.txt", USERFS_OPEN_TRUNCATE, 0U, "new");
	expect_size(&env, "t.txt", 3U);
	program_write(&env, "t.txt", USERFS_OPEN_TRUNCATE, 0U, "newer");
	wait_settled(&env);
	CHECK(fake_open(env.session, "e.txt", USERFS_OPEN_TRUNCATE, &file) == 0);
	CHECK(fake_size(file) == 0U);
	expect_size(&env, "e.txt", 0U);
	fake_close(file);
	wait_settled(&env);
	expect_size(&env, "e.txt", 0U);

	/* A live content is cut in place. */
	CHECK(fake_open(env.session, "l.txt", 0U, &file) == 0);
	CHECK(fake_open(env.session, "l.txt", USERFS_OPEN_TRUNCATE, &other) == 0);
	CHECK(fake_write(other, 0U, "cut", 3U) == 0);
	fake_close(other);
	fake_close(file);
	wait_settled(&env);
	send_changes(&env);
	env_round(&env);
	expect_model(&model, model.root_id, "t.txt", "newer");
	expect_model(&model, model.root_id, "e.txt", "");
	expect_model(&model, model.root_id, "l.txt", "cut");
	CHECK(model.make_count == 0U);
	env_close(&env);
	cl_model_destroy(&model);
}

/* The time a program sets is shown, opened and sent. */
static void
test_set_time(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_model_item item;
	struct userfs_attr attr;
	struct fake_file *file;
	struct stat info;
	char id[128];
	char made_id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "s.txt", "set", 3U, 1000, id) == 0);
	env_open(&env, base, "time", &model);
	env_round(&env);

	/* A file at the service: a change of only the time. */
	CHECK(fake_set_time(env.session, "s.txt", 5000) == 0);
	expect_time(&env, "s.txt", 5000);
	send_changes(&env);
	CHECK(cl_model_get_item(&model, id, &item) == 0);
	CHECK(item.modified == 5000);
	env_round(&env);
	free(item.bytes);
	env_round(&env);
	expect_time(&env, "s.txt", 5000);

	/* A new file, its write settled or not. */
	program_create(&env, "p.txt", "preserved");
	CHECK(fake_set_time(env.session, "p.txt", 6000) == 0);
	expect_time(&env, "p.txt", 6000);
	wait_settled(&env);
	expect_time(&env, "p.txt", 6000);
	CHECK(fake_open(env.session, "p.txt", 0U, &file) == 0);
	CHECK(fstat(fake_descriptor(file), &info) == 0);
	fake_close(file);
	send_changes(&env);
	env_round(&env);
	expect_time(&env, "p.txt", 6000);
	CHECK(cl_model_count_live(&model, model.root_id, "p.txt") == 1U);
	CHECK(cl_model_find_live(&model, model.root_id, "p.txt", &item) == 0);
	(void)snprintf(made_id, sizeof(made_id), "%s", item.id);
	CHECK(item.modified == 6000);
	free(item.bytes);
	CHECK(fake_stat(env.session, "p.txt", &attr) == 0);
	env_close(&env);
	cl_model_destroy(&model);
}

/* A line of what a program was told was written. */
static void
ack(
	int acks,
	const char *name,
	const char *bytes)
{
	char line[256];
	int length;

	length = snprintf(line, sizeof(line), "%s\t%s\n", name, bytes);
	CHECK(write(acks, line, (size_t)length) == length);
}

/* What the children do until they are killed. */
static void
scenario(
	struct env *env,
	int acks)
{
	struct fake_file *file;

	CHECK(fake_create(env->session, "new.txt", &file) == 0);
	CHECK(fake_write(file, 0U, "fresh data 1", 12U) == 0);
	CHECK(fake_sync(file) == 0);
	ack(acks, "new.txt", "fresh data 1");
	fake_close(file);

	CHECK(fake_open(env->session, "w.txt", 0U, &file) == 0);
	CHECK(fake_write(file, 0U, "modified!", 9U) == 0);
	CHECK(fake_sync(file) == 0);
	ack(acks, "w.txt", "modified!");
	fake_close(file);

	CHECK(fake_open(env->session, "t.txt", USERFS_OPEN_TRUNCATE, &file) == 0);
	CHECK(fake_write(file, 0U, "truncated", 9U) == 0);
	CHECK(fake_sync(file) == 0);
	ack(acks, "t.txt", "truncated");
	fake_close(file);
	wait_settled(env);
}

/* The next daemon over a killed one: everything told is at the service. */
static void
check_after_kill(
	const char *base,
	const char *name,
	struct cl_model *model,
	const char *acks)
{
	struct env env;
	struct cl_model_item item;
	char line[256];
	char *tab;
	FILE *stream;
	int acked_w;
	int acked_t;
	size_t live;

	env_open(&env, base, name, model);
	wait_settled(&env);
	send_changes(&env);
	env_round(&env);
	acked_w = 0;
	acked_t = 0;
	stream = fopen(acks, "r");
	CHECK(stream != NULL);
	while (fgets(line, sizeof(line), stream) != NULL) {
		line[strcspn(line, "\n")] = '\0';
		tab = strchr(line, '\t');
		CHECK(tab != NULL);
		*tab = '\0';
		acked_w |= strcmp(line, "w.txt") == 0;
		acked_t |= strcmp(line, "t.txt") == 0;
		expect_model(model, model->root_id, line, tab + 1);
	}
	(void)fclose(stream);

	/* What was not told is the old or the new, never something else. */
	CHECK(cl_model_find_live(model, model->root_id, "w.txt", &item) == 0);
	CHECK(acked_w != 0 || (item.len == 6U && memcmp(item.bytes, "remote", 6U) == 0) ||
	      (item.len == 9U && memcmp(item.bytes, "modified!", 9U) == 0));
	free(item.bytes);
	CHECK(cl_model_find_live(model, model->root_id, "t.txt", &item) == 0);
	CHECK(acked_t != 0 || (item.len == 6U && memcmp(item.bytes, "before", 6U) == 0) ||
	      (item.len == 9U && memcmp(item.bytes, "truncated", 9U) == 0));
	free(item.bytes);

	/* No copy beside any of them. */
	live = cl_model_count_live(model, model->root_id, "new.txt");
	CHECK(live <= 1U);
	CHECK(model->make_count == live);
	env_close(&env);
}

/* The next daemon after the machine went down: everything told is somewhere. */
static void
check_after_power(
	const char *base,
	const char *name,
	struct cl_model *model,
	const char *acks)
{
	struct env env;
	struct cl_model_item item;
	char line[256];
	char *tab;
	FILE *stream;

	test_boot = "boot2";
	env_open(&env, base, name, model);
	wait_settled(&env);
	send_and_round(&env);
	stream = fopen(acks, "r");
	CHECK(stream != NULL);
	while (fgets(line, sizeof(line), stream) != NULL) {
		line[strcspn(line, "\n")] = '\0';
		tab = strchr(line, '\t');
		CHECK(tab != NULL);
		if (cl_model_has_bytes(model, tab + 1, strlen(tab + 1)) == 0) {
			fprintf(stderr, "%s: \"%s\" is nowhere\n", name, tab + 1);
			exit(1);
		}
	}
	(void)fclose(stream);

	/* Each name has the old bytes or the new. */
	CHECK(cl_model_find_live(model, model->root_id, "w.txt", &item) == 0);
	CHECK((item.len == 6U && memcmp(item.bytes, "remote", 6U) == 0) ||
	      (item.len == 9U && memcmp(item.bytes, "modified!", 9U) == 0));
	free(item.bytes);
	CHECK(cl_model_find_live(model, model->root_id, "t.txt", &item) == 0);
	CHECK((item.len == 6U && memcmp(item.bytes, "before", 6U) == 0) ||
	      (item.len == 9U && memcmp(item.bytes, "truncated", 9U) == 0));
	free(item.bytes);
	CHECK(cl_model_count_live(model, model->root_id, "new.txt") <= 1U);
	env_close(&env);
	test_boot = "boot1";
}

/* A daemon killed at every point of the store, one run for each. */
static void
test_each_line_killed(
	const char *base)
{
	static const char *const tags[] = {
		"create_after_file", "create_after_dir_fsync", "create_after_commit",
		"modify_before_fsync", "modify_after_fsync", "modify_before_commit",
		"modify_after_commit", "modify_before_rename", "modify_after_rename",
		"modify_after_edit_fsync", "modify_after_cache_fsync",
		"truncate_after_file", "truncate_after_dir_fsync", "truncate_after_commit",
		"filled_before_fsync", "filled_after_fsync",
		"finish_before_fsync", "finish_before_hash", "finish_after_hash",
		"finish_before_link", "finish_after_link", "finish_after_payload_fsync",
		"finish_before_add", "finish_after_add", "finish_before_commit",
		"finish_after_commit", "finish_before_rename", "finish_after_rename"
	};
	struct cl_model model;
	struct env env;
	char name[32];
	char acks[1024];
	char id[128];
	size_t tag;
	pid_t child;
	pid_t waited;
	int status;
	int skip;
	int descriptor;
	unsigned killed;

	killed = 0U;
	for (tag = 0U; tag < sizeof(tags) / sizeof(tags[0]); tag++) {
		for (skip = 0; skip < 6; skip++) {
			(void)snprintf(name, sizeof(name), "kill-%zu-%d", tag, skip);
			(void)snprintf(acks, sizeof(acks), "%s/%s.acks", base, name);
			cl_model_init(&model, 'q', 0, 0, 0U);
			CHECK(cl_model_put_file(&model, model.root_id, "w.txt", "remote", 6U, 1000, id) == 0);
			CHECK(cl_model_put_file(&model, model.root_id, "t.txt", "before", 6U, 1000, id) == 0);
			descriptor = open(acks, O_WRONLY | O_CREAT | O_EXCL, 0600);
			CHECK(descriptor >= 0);
			(void)fflush(stdout);
			child = fork();
			CHECK(child >= 0);
			if (child == 0) {
				env_open(&env, base, name, &model);
				env_round(&env);
				(void)snprintf(stop_tag, sizeof(stop_tag), "%s", tags[tag]);
				stop_skip = skip / 2;
				scenario(&env, descriptor);
				_exit(0);
			}
			waited = waitpid(child, &status, 0);
			CHECK(waited == child);
			CHECK(close(descriptor) == 0);
			if (WIFEXITED(status)) {
				CHECK(WEXITSTATUS(status) == 0);
			} else {
				CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
				killed++;
				if (skip % 2 == 0)
					check_after_kill(base, name, &model, acks);
				else
					check_after_power(base, name, &model, acks);
			}
			cl_model_destroy(&model);
		}
	}
	printf("cloud-write: each_line_killed: %u kills\n", killed);
	CHECK(killed >= 60U);
}

/* One step of the sender, so that a fault leaves its change waiting. */
static void
send_once(
	struct env *env)
{
	int64_t next_time;
	int again;

	test_advance(15000LL);
	next_time = 0;
	again = 0;
	CHECK(cl_engine_sender_step(env->account, NULL, &next_time, &again) == 0);
}

static void
expect_gone(
	struct env *env,
	const char *path)
{
	struct userfs_attr attr;
	int error;

	error = fake_stat(env->session, path, &attr);
	if (error != ENOENT) {
		fprintf(stderr, "stat %s: %s, not ENOENT\n", path, strerror(error));
		exit(1);
	}
}

/*
 * Folders and names: made, moved and removed, and the same tree arrives.
 */
static void
test_names(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_model_item item;
	uint64_t replaced;
	uint64_t made;
	char folder_id[128];
	char file_id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_mkdir(&model, model.root_id, "d", folder_id) == 0);
	CHECK(cl_model_put_file(&model, folder_id, "x.txt", "there", 5U, 1000, file_id) == 0);
	env_open(&env, base, "names", &model);
	env_round(&env);

	CHECK(fake_mkdir(env.session, "new") == 0);
	CHECK(fake_mkdir(env.session, "new") == EEXIST);
	CHECK(fake_mkdir(env.session, "d") == EEXIST);
	program_create(&env, "new/a.txt", "inside");
	CHECK(fake_mkdir(env.session, "new/sub") == 0);
	CHECK(fake_rename(env.session, "new", "new/sub/new", 0U, NULL) == EINVAL);
	replaced = 1U;
	CHECK(fake_rename(env.session, "new", "moved", 0U, &replaced) == 0);
	CHECK(replaced == 0U);
	expect_gone(&env, "new");
	expect_file(&env, "moved/a.txt", "inside");
	CHECK(fake_rename(env.session, "moved/a.txt", "d/x.txt", USERFS_RENAME_NOREPLACE, NULL) == EEXIST);
	CHECK(fake_rename(env.session, "moved/a.txt", "moved", 0U, NULL) == EISDIR);
	CHECK(fake_rename(env.session, "moved", "d/x.txt", 0U, NULL) == ENOTDIR);
	CHECK(fake_rmdir(env.session, "moved") == ENOTEMPTY);
	CHECK(fake_rmdir(env.session, "moved/sub") == 0);
	CHECK(fake_unlink(env.session, "d") == EISDIR);
	CHECK(fake_rmdir(env.session, "d/x.txt") == ENOTDIR);
	CHECK(fake_unlink(env.session, "d/y.txt") == ENOENT);
	CHECK(fake_unlink(env.session, "d/x.txt") == 0);
	expect_gone(&env, "d/x.txt");
	CHECK(fake_rmdir(env.session, "d") == 0);
	expect_gone(&env, "d");

	/* A file moved into a folder made here. */
	CHECK(fake_mkdir(env.session, "other") == 0);
	CHECK(fake_rename(env.session, "moved/a.txt", "other/b.txt", 0U, NULL) == 0);
	expect_file(&env, "other/b.txt", "inside");

	wait_settled(&env);
	send_changes(&env);
	env_round(&env);
	CHECK(cl_model_count_live(&model, model.root_id, "d") == 0U);
	CHECK(cl_model_count_live(&model, model.root_id, "new") == 0U);
	CHECK(cl_model_count_live(&model, model.root_id, "moved") == 1U);
	CHECK(cl_model_find_live(&model, model.root_id, "other", &item) == 0);
	(void)snprintf(folder_id, sizeof(folder_id), "%s", item.id);
	free(item.bytes);
	expect_model(&model, folder_id, "b.txt", "inside");
	expect_file(&env, "other/b.txt", "inside");

	/* What never reached the service leaves nothing there. */
	made = model.make_count;
	CHECK(fake_mkdir(env.session, "brief") == 0);
	program_create(&env, "brief/t.txt", "brief");
	CHECK(fake_unlink(env.session, "brief/t.txt") == 0);
	CHECK(fake_rmdir(env.session, "brief") == 0);
	wait_settled(&env);
	send_changes(&env);
	env_round(&env);
	CHECK(model.make_count == made);
	CHECK(cl_model_count_live(&model, model.root_id, "brief") == 0U);
	expect_gone(&env, "brief");
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * A file's name is removed while a program holds it, before or after its first
 * write: the program writes and reads on, and the name does not come back.
 */
static void
test_unlinked_then_written(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_model_item item;
	struct fake_file *file;
	char bytes[64];
	char name[32];
	char path[512];
	char id[128];
	size_t got;
	int existing;
	int before;

	for (existing = 0; existing < 2; existing++) {
		for (before = 0; before < 2; before++) {
			cl_model_init(&model, 'q', 0, 0, 0U);
			CHECK(cl_model_put_file(&model, model.root_id, "e.txt", "there", 5U, 1000, id) == 0);
			(void)snprintf(path, sizeof(path), "unlinked-%d-%d", existing, before);
			env_open(&env, base, path, &model);
			env_round(&env);
			(void)snprintf(name, sizeof(name), "%s", existing != 0 ? "e.txt" : "n.txt");
			if (existing != 0)
				CHECK(fake_open(env.session, name, 0U, &file) == 0);
			else
				CHECK(fake_create(env.session, name, &file) == 0);
			if (before != 0)
				CHECK(fake_write(file, 0U, "early", 5U) == 0);
			CHECK(fake_unlink(env.session, name) == 0);
			expect_gone(&env, name);
			CHECK(fake_write(file, 5U, " later", 6U) == 0);
			fake_flush(file);
			got = 0U;
			CHECK(fake_read(file, 0U, bytes, sizeof(bytes), &got) == 0);
			CHECK(got == 11U && memcmp(bytes + 5, " later", 6U) == 0);
			CHECK(before == 0 || memcmp(bytes, "early", 5U) == 0);
			CHECK(fake_size(file) == 11U);
			fake_close(file);
			expect_gone(&env, name);
			wait_settled(&env);
			send_changes(&env);
			env_round(&env);
			expect_gone(&env, name);
			CHECK(cl_model_count_live(&model, model.root_id, name) == 0U);
			CHECK(model.make_count == 0U);
			CHECK(model.content_count == 0U);
			if (existing != 0) {
				CHECK(cl_model_get_item(&model, id, &item) == 0);
				CHECK(item.trashed != 0);
				free(item.bytes);
			}
			env_close(&env);
			cl_model_destroy(&model);
		}
	}
}

/*
 * A new file whose making may have arrived is removed: a removal follows it,
 * and it does not come back with the next round.
 */
static void
test_made_but_unsure_then_removed(
	const char *base)
{
	struct cl_model model;
	struct cl_model_fault fault;
	struct env env;

	cl_model_init(&model, 'q', 0, 0, 0U);
	env_open(&env, base, "unsure", &model);
	env_round(&env);
	memset(&fault, 0, sizeof(fault));
	fault.active = 1;
	fault.op_filter = 1;
	fault.kind = CL_MODEL_FAULT_CUT_AFTER;
	cl_model_add_fault(&model, &fault);
	program_create(&env, "u.txt", "maybe");
	wait_settled(&env);
	send_once(&env);
	CHECK(model.faults[0].active == 0);
	CHECK(cl_model_count_live(&model, model.root_id, "u.txt") == 1U);
	CHECK(fake_unlink(env.session, "u.txt") == 0);
	expect_gone(&env, "u.txt");
	send_changes(&env);
	env_round(&env);
	expect_gone(&env, "u.txt");
	CHECK(cl_model_count_live(&model, model.root_id, "u.txt") == 0U);
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * A file renamed while a program has it: the new name stays, whether the
 * program changed its bytes or not.
 */
static void
test_renamed_while_open(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	char id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "k.txt", "same", 4U, 1000, id) == 0);
	env_open(&env, base, "renamed", &model);
	env_round(&env);

	/* Written back as it was: only the name changes. */
	CHECK(fake_open(env.session, "k.txt", 0U, &file) == 0);
	CHECK(fake_write(file, 0U, "same", 4U) == 0);
	CHECK(fake_rename(env.session, "k.txt", "m.txt", 0U, NULL) == 0);
	expect_gone(&env, "k.txt");
	fake_close(file);
	wait_settled(&env);
	expect_file(&env, "m.txt", "same");

	/* A new file renamed before its close. */
	CHECK(fake_create(env.session, "t.tmp", &file) == 0);
	CHECK(fake_write(file, 0U, "first", 5U) == 0);
	CHECK(fake_rename(env.session, "t.tmp", "final.txt", 0U, NULL) == 0);
	CHECK(fake_write(file, 5U, " second", 7U) == 0);
	fake_close(file);
	wait_settled(&env);
	expect_gone(&env, "t.tmp");
	expect_file(&env, "final.txt", "first second");

	/* Renamed once more before anything went. */
	CHECK(fake_rename(env.session, "final.txt", "last.txt", 0U, NULL) == 0);
	send_changes(&env);
	env_round(&env);
	expect_model(&model, model.root_id, "m.txt", "same");
	expect_model(&model, model.root_id, "last.txt", "first second");
	CHECK(cl_model_count_live(&model, model.root_id, "k.txt") == 0U);
	CHECK(cl_model_count_live(&model, model.root_id, "t.tmp") == 0U);
	CHECK(cl_model_count_live(&model, model.root_id, "final.txt") == 0U);
	CHECK(model.content_count == 0U);
	env_close(&env);
	cl_model_destroy(&model);
}

/* How many things the top of the service shows. */
static size_t
live_at_root(
	struct cl_model *model)
{
	size_t count;
	size_t index;

	count = 0U;
	(void)pthread_mutex_lock(&model->lock);
	for (index = 0U; index < model->item_count; index++) {
		if (model->items[index].used != 0 && model->items[index].trashed == 0 &&
		    strcmp(model->items[index].parent, model->root_id) == 0)
			count++;
	}
	(void)pthread_mutex_unlock(&model->lock);
	return count;
}

static void
expect_content(
	struct cl_model *model,
	const char *id,
	const char *want)
{
	struct cl_model_item item;

	CHECK(cl_model_get_item(model, id, &item) == 0);
	if (item.trashed != 0 || item.len != strlen(want) || memcmp(item.bytes, want, item.len) != 0) {
		fprintf(stderr, "model %s: \"%.*s\" trashed %d, not \"%s\"\n", id, (int)item.len,
		    (const char *)item.bytes, item.trashed, want);
		exit(1);
	}
	free(item.bytes);
}

/*
 * A program saves by writing a temporary file and renaming it over the file:
 * every state of the temporary file over every state of the file.
 */
static void
test_saved_by_rename(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_model_item item;
	struct fake_file *saved;
	struct fake_file *landed;
	uint64_t replaced;
	char name[64];
	char id[128];
	int from;
	int onto;
	int there;

	for (from = 0; from < 5; from++) {
		for (onto = 0; onto < 5; onto++) {
			cl_model_init(&model, 'q', 0, 0, 0U);
			there = onto == 0 || onto == 1 || onto == 4;
			if (there != 0)
				CHECK(cl_model_put_file(&model, model.root_id, "d.txt", "old d", 5U, 1000, id) == 0);
			(void)snprintf(name, sizeof(name), "saved-%d-%d", from, onto);
			env_open(&env, base, name, &model);
			env_round(&env);
			saved = NULL;
			landed = NULL;

			/* A temporary file already at the service is made first. */
			if (from == 2 || from == 4) {
				program_create(&env, "t.tmp", from == 2 ? "new s" : "first s");
				wait_settled(&env);
				send_changes(&env);
				env_round(&env);
			}

			/* The file renamed onto. */
			if (onto == 1) {
				program_write(&env, "d.txt", USERFS_OPEN_TRUNCATE, 0U, "pending d");
				wait_settled(&env);
			} else if (onto == 2) {
				program_create(&env, "d.txt", "made d");
				wait_settled(&env);
			} else if (onto == 3) {
				CHECK(fake_create(env.session, "d.txt", &landed) == 0);
				CHECK(fake_write(landed, 0U, "open d", 6U) == 0);
			} else if (onto == 4) {
				CHECK(fake_create(env.session, "x.tmp", &landed) == 0);
				CHECK(fake_write(landed, 0U, "onto d", 6U) == 0);
				CHECK(fake_rename(env.session, "x.tmp", "d.txt", 0U, NULL) == 0);
			}

			/* The temporary file. */
			if (from == 0) {
				CHECK(fake_create(env.session, "t.tmp", &saved) == 0);
				CHECK(fake_write(saved, 0U, "new s", 5U) == 0);
			} else if (from == 1) {
				program_create(&env, "t.tmp", "new s");
				wait_writes(&env, landed != NULL ? 1U : 0U);
			} else if (from == 3) {
				program_create(&env, "t.tmp", "first s");
				wait_writes(&env, landed != NULL ? 1U : 0U);
			}
			if (from == 3 || from == 4) {
				CHECK(fake_open(env.session, "t.tmp", USERFS_OPEN_TRUNCATE, &saved) == 0);
				CHECK(fake_write(saved, 0U, "new s", 5U) == 0);
			}

			replaced = 0U;
			CHECK(fake_rename(env.session, "t.tmp", "d.txt", 0U, &replaced) == 0);
			CHECK(onto == 5 || replaced != 0U);
			expect_gone(&env, "t.tmp");
			if (from != 0 && from != 3 && from != 4) {
				expect_size(&env, "d.txt", 5U);
				expect_file(&env, "d.txt", "new s");
			}
			if (saved != NULL)
				fake_close(saved);
			if (landed != NULL)
				fake_close(landed);
			expect_gone(&env, "t.tmp");
			expect_file(&env, "d.txt", "new s");
			wait_settled(&env);
			send_changes(&env);
			env_round(&env);
			expect_gone(&env, "t.tmp");
			expect_file(&env, "d.txt", "new s");
			expect_model(&model, model.root_id, "d.txt", "new s");
			if (live_at_root(&model) != 1U) {
				fprintf(stderr, "%s: %zu at the top\n", name, live_at_root(&model));
				exit(1);
			}
			/* A temporary file the service never had leaves D its id. */
			if (there != 0 && from != 2 && from != 4)
				expect_content(&model, id, "new s");
			if (there != 0 && (from == 2 || from == 4)) {
				CHECK(cl_model_get_item(&model, id, &item) == 0);
				CHECK(item.trashed != 0);
				free(item.bytes);
			}
			env_close(&env);
			cl_model_destroy(&model);
		}
	}
}

/*
 * A file that took another's name is then replaced, removed or moved: the one
 * it replaced never shows again.
 */
static void
test_replaced_and_moved_on(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_model_item item;
	struct fake_file *second;
	char name[64];
	char id[128];
	const char *last;
	int state;
	int then;

	for (state = 0; state < 3; state++) {
		for (then = 0; then < 6; then++) {
			cl_model_init(&model, 'q', 0, 0, 0U);
			CHECK(cl_model_put_file(&model, model.root_id, "f1.txt", "one", 3U, 1000, id) == 0);
			(void)snprintf(name, sizeof(name), "moved-on-%d-%d", state, then);
			env_open(&env, base, name, &model);
			env_round(&env);
			second = NULL;

			/* f2 takes f1's name. */
			if (state == 0) {
				CHECK(fake_create(env.session, "f2.tmp", &second) == 0);
				CHECK(fake_write(second, 0U, "two", 3U) == 0);
			} else {
				program_create(&env, "f2.tmp", "two");
				wait_settled(&env);
				if (state == 2) {
					send_changes(&env);
					env_round(&env);
				}
			}
			CHECK(fake_rename(env.session, "f2.tmp", "f1.txt", 0U, NULL) == 0);

			if (then == 0) {
				program_create(&env, "f3.tmp", "three");
				wait_writes(&env, second != NULL ? 1U : 0U);
				CHECK(fake_rename(env.session, "f3.tmp", "f1.txt", 0U, NULL) == 0);
				expect_file(&env, "f1.txt", "three");
			} else if (then == 1) {
				CHECK(fake_unlink(env.session, "f1.txt") == 0);
				expect_gone(&env, "f1.txt");
			} else {
				CHECK(fake_rename(env.session, "f1.txt", "g.txt", 0U, NULL) == 0);
				expect_gone(&env, "f1.txt");
				expect_file(&env, "g.txt", "two");
				/* A second rename, at once or after the first one went. */
				if (then >= 4) {
					if (then == 5)
						send_changes(&env);
					CHECK(fake_rename(env.session, "g.txt", "h.txt", 0U, NULL) == 0);
					expect_gone(&env, "g.txt");
					expect_file(&env, "h.txt", "two");
				}
				if (then >= 3)
					program_create(&env, "f1.txt", "again");
			}
			/* Sent while f2 is open still: the thing moved with its old bytes. */
			if (second != NULL && then >= 3) {
				wait_writes(&env, 1U);
				send_changes(&env);
				expect_model(&model, model.root_id, then == 3 ? "g.txt" : "h.txt", "one");
				expect_model(&model, model.root_id, "f1.txt", "again");
				CHECK(live_at_root(&model) == 2U);
			}
			if (second != NULL)
				fake_close(second);
			wait_settled(&env);
			send_changes(&env);
			env_round(&env);

			if (then == 0) {
				expect_file(&env, "f1.txt", "three");
				expect_model(&model, model.root_id, "f1.txt", "three");
				CHECK(live_at_root(&model) == 1U);
			} else if (then == 1) {
				expect_gone(&env, "f1.txt");
				CHECK(live_at_root(&model) == 0U);
				CHECK(cl_model_get_item(&model, id, &item) == 0);
				CHECK(item.trashed != 0);
				free(item.bytes);
			} else {
				last = then >= 4 ? "h.txt" : "g.txt";
				expect_file(&env, last, "two");
				expect_model(&model, model.root_id, last, "two");
				if (then == 2) {
					expect_gone(&env, "f1.txt");
					CHECK(live_at_root(&model) == 1U);
				} else {
					expect_file(&env, "f1.txt", "again");
					expect_model(&model, model.root_id, "f1.txt", "again");
					CHECK(live_at_root(&model) == 2U);
				}
			}
			expect_gone(&env, "f2.tmp");
			env_close(&env);
			cl_model_destroy(&model);
		}
	}
}

/*
 * The daemon dies after the thing whose place a new write took has moved at the
 * service, the write still open: the thing keeps its old bytes there, the new
 * file under the old name stays, and the next daemon sends what was written.
 */
static void
test_killed_after_the_move(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct env next;
	struct fake_file *second;
	char id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "f1.txt", "one", 3U, 1000, id) == 0);
	env_open(&env, base, "killed-after-move", &model);
	env_round(&env);

	CHECK(fake_create(env.session, "f2.tmp", &second) == 0);
	CHECK(fake_write(second, 0U, "two", 3U) == 0);
	CHECK(fake_rename(env.session, "f2.tmp", "f1.txt", 0U, NULL) == 0);
	CHECK(fake_rename(env.session, "f1.txt", "g.txt", 0U, NULL) == 0);
	program_create(&env, "f1.txt", "again");
	wait_writes(&env, 1U);
	send_changes(&env);
	fake_flush(second);
	env_kill(&env);

	expect_model(&model, model.root_id, "g.txt", "one");
	expect_model(&model, model.root_id, "f1.txt", "again");
	CHECK(live_at_root(&model) == 2U);
	fake_close(second);
	userfs_session_close(env.session);

	env_open(&next, base, "killed-after-move", &model);
	wait_settled(&next);
	send_changes(&next);
	env_round(&next);
	expect_model(&model, model.root_id, "g.txt", "two");
	expect_model(&model, model.root_id, "f1.txt", "again");
	CHECK(live_at_root(&model) == 2U);
	env_close(&next);
	cl_model_destroy(&model);
}

/*
 * A daemon killed between the new name of the write and the MOVE of the thing
 * it replaces: what was written arrives, and under the new name.
 */
static void
test_killed_between_name_and_move(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *second;
	char id[128];
	pid_t child;
	int status;

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "f1.txt", "one", 3U, 1000, id) == 0);
	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		env_open(&env, base, "killed-between", &model);
		env_round(&env);
		CHECK(fake_create(env.session, "f2.tmp", &second) == 0);
		CHECK(fake_write(second, 0U, "two", 3U) == 0);
		CHECK(fake_sync(second) == 0);
		CHECK(fake_rename(env.session, "f2.tmp", "f1.txt", 0U, NULL) == 0);
		(void)snprintf(stop_tag, sizeof(stop_tag), "%s", "rename_after_name");
		stop_skip = 0;
		(void)fake_rename(env.session, "f1.txt", "g.txt", 0U, NULL);
		_exit(0);
	}
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

	env_open(&env, base, "killed-between", &model);
	wait_settled(&env);
	send_changes(&env);
	env_round(&env);
	expect_model(&model, model.root_id, "g.txt", "two");
	expect_file(&env, "g.txt", "two");
	expect_gone(&env, "f1.txt");
	CHECK(live_at_root(&model) == 1U);
	env_close(&env);
	cl_model_destroy(&model);
}

/* Renamed over the file and then on, before the close. */
static void
test_renamed_before_the_close(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	char name[64];
	char id[128];
	int waiting;

	for (waiting = 0; waiting < 2; waiting++) {
		cl_model_init(&model, 'q', 0, 0, 0U);
		CHECK(cl_model_put_file(&model, model.root_id, "d.txt", "old", 3U, 1000, id) == 0);
		(void)snprintf(name, sizeof(name), "before-close-%d", waiting);
		env_open(&env, base, name, &model);
		env_round(&env);
		if (waiting != 0) {
			program_write(&env, "d.txt", USERFS_OPEN_TRUNCATE, 0U, "pending");
			wait_settled(&env);
		}
		CHECK(fake_create(env.session, "t.tmp", &file) == 0);
		CHECK(fake_write(file, 0U, "new", 3U) == 0);
		CHECK(fake_rename(env.session, "t.tmp", "d.txt", 0U, NULL) == 0);
		CHECK(fake_rename(env.session, "d.txt", "e.txt", 0U, NULL) == 0);
		CHECK(fake_write(file, 3U, " text", 5U) == 0);
		fake_close(file);
		wait_settled(&env);
		send_changes(&env);
		env_round(&env);
		expect_gone(&env, "d.txt");
		expect_gone(&env, "t.tmp");
		expect_file(&env, "e.txt", "new text");
		expect_model(&model, model.root_id, "e.txt", "new text");
		CHECK(live_at_root(&model) == 1U);
		env_close(&env);
		cl_model_destroy(&model);
	}
}

/* A folder renamed onto an empty folder, which the service has or not. */
static void
test_folder_over_empty_folder(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_model_item item;
	uint64_t replaced;
	char name[64];
	char id[128];
	int there;

	for (there = 0; there < 2; there++) {
		cl_model_init(&model, 'q', 0, 0, 0U);
		if (there != 0)
			CHECK(cl_model_mkdir(&model, model.root_id, "b", id) == 0);
		(void)snprintf(name, sizeof(name), "folder-over-%d", there);
		env_open(&env, base, name, &model);
		env_round(&env);
		if (there == 0)
			CHECK(fake_mkdir(env.session, "b") == 0);
		CHECK(fake_mkdir(env.session, "a") == 0);
		program_create(&env, "a/f.txt", "in a");
		wait_settled(&env);
		replaced = 0U;
		CHECK(fake_rename(env.session, "a", "b", 0U, &replaced) == 0);
		CHECK(replaced != 0U);
		expect_gone(&env, "a");
		expect_file(&env, "b/f.txt", "in a");
		send_changes(&env);
		env_round(&env);
		expect_file(&env, "b/f.txt", "in a");
		CHECK(live_at_root(&model) == 1U);
		CHECK(cl_model_find_live(&model, model.root_id, "b", &item) == 0);
		expect_model(&model, item.id, "f.txt", "in a");
		free(item.bytes);
		env_close(&env);
		cl_model_destroy(&model);
	}
}

/*
 * A file being made is written again while it is renamed over a file: only its
 * own writes leave no copy beside; a change another machine made after the
 * first bytes arrived is kept, and the new bytes go beside it.
 */
static void
test_two_writers_after_rename(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	char name[64];
	char id[128];
	int theirs;
	int seen;

	for (theirs = 0; theirs < 2; theirs++) {
		for (seen = 0; seen < 2; seen++) {
			cl_model_init(&model, 'q', 0, 0, 0U);
			CHECK(cl_model_put_file(&model, model.root_id, "d.txt", "old", 3U, 1000, id) == 0);
			(void)snprintf(name, sizeof(name), "two-%d-%d", theirs, seen);
			env_open(&env, base, name, &model);
			env_round(&env);
			program_create(&env, "t.tmp", "first");
			wait_settled(&env);
			CHECK(fake_open(env.session, "t.tmp", 0U, &file) == 0);
			CHECK(fake_write(file, 5U, " more", 5U) == 0);
			CHECK(fake_rename(env.session, "t.tmp", "d.txt", 0U, NULL) == 0);
			send_changes(&env);
			expect_content(&model, id, "first");
			if (theirs != 0)
				CHECK(cl_model_update_file(&model, id, "theirs", 6U, 2000) == 0);
			if (seen != 0)
				env_round(&env);
			fake_close(file);
			wait_settled(&env);
			send_changes(&env);
			env_round(&env);
			if (theirs == 0) {
				expect_content(&model, id, "first more");
				CHECK(live_at_root(&model) == 1U);
			} else {
				expect_content(&model, id, "theirs");
				CHECK(cl_model_has_bytes(&model, "first more", 10U) != 0);
				CHECK(live_at_root(&model) == 2U);
			}
			env_close(&env);
			cl_model_destroy(&model);
		}
	}
}

/*
 * A daemon killed at each point of a rename over a file, the renamed one being
 * made and written: what the program synced is at the service or on the way.
 */
static void
test_killed_in_rename(
	const char *base)
{
	static const char *const tags[] = {
		"rename_after_content", "rename_after_drop", "became_before_commit", "became_after_commit",
		"rename_after_became", "rename_after_moved", "rename_after_unmake"
	};
	struct cl_model model;
	struct env env;
	struct cl_model_item item;
	struct fake_file *file;
	char name[64];
	char id[128];
	size_t tag;
	pid_t child;
	pid_t waited;
	int status;

	for (tag = 0U; tag < sizeof(tags) / sizeof(tags[0]); tag++) {
		cl_model_init(&model, 'q', 0, 0, 0U);
		CHECK(cl_model_put_file(&model, model.root_id, "d.txt", "old", 3U, 1000, id) == 0);
		(void)snprintf(name, sizeof(name), "rename-kill-%zu", tag);
		(void)fflush(stdout);
		child = fork();
		CHECK(child >= 0);
		if (child == 0) {
			env_open(&env, base, name, &model);
			env_round(&env);
			program_create(&env, "t.tmp", "first");
			wait_settled(&env);
			CHECK(fake_open(env.session, "t.tmp", 0U, &file) == 0);
			CHECK(fake_write(file, 5U, " more", 5U) == 0);
			CHECK(fake_sync(file) == 0);
			(void)snprintf(stop_tag, sizeof(stop_tag), "%s", tags[tag]);
			stop_skip = 0;
			(void)fake_rename(env.session, "t.tmp", "d.txt", 0U, NULL);
			_exit(0);
		}
		waited = waitpid(child, &status, 0);
		CHECK(waited == child);
		CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
		env_open(&env, base, name, &model);
		wait_settled(&env);
		send_changes(&env);
		env_round(&env);
		if (cl_model_has_bytes(&model, "first more", 10U) == 0) {
			fprintf(stderr, "%s: the synced bytes are nowhere\n", tags[tag]);
			exit(1);
		}
		CHECK(cl_model_find_live(&model, model.root_id, "d.txt", &item) == 0);
		CHECK((item.len == 3U && memcmp(item.bytes, "old", 3U) == 0) ||
		      (item.len == 5U && memcmp(item.bytes, "first", 5U) == 0) ||
		      (item.len == 10U && memcmp(item.bytes, "first more", 10U) == 0));
		free(item.bytes);
		env_close(&env);
		cl_model_destroy(&model);
	}
}

/* Live files whose name says they were restored, with these bytes (NULL: any). */
static size_t
restored_copies(
	struct cl_model *model,
	const char *want)
{
	const struct cl_model_item *item;
	size_t index;
	size_t count;

	count = 0U;
	(void)pthread_mutex_lock(&model->lock);
	for (index = 0U; index < model->item_count; index++) {
		item = &model->items[index];
		if (item->used == 0 || item->trashed != 0 || strstr(item->name, "\xe5\xbe\xa9\xe5\x85\x83") == NULL)
			continue;
		if (want == NULL || (item->len == strlen(want) && memcmp(item->bytes, want, item->len) == 0))
			count++;
	}
	(void)pthread_mutex_unlock(&model->lock);
	return count;
}

/* Sends what waits and reads the service again. */
static void
send_and_round(
	struct env *env)
{
	send_changes(env);
	env_round(env);
}

/*
 * The machine goes down while a program writes: what the service had stays,
 * and what was written beside it arrives as a restored copy; a new file
 * arrives as itself, and an emptied one with nothing written stays as it was.
 */
static void
test_power_lost_while_writing(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	char name[64];
	char id[128];
	pid_t child;
	int status;
	int kind;

	for (kind = 0; kind < 7; kind++) {
		cl_model_init(&model, 'q', 0, 0, 0U);
		CHECK(cl_model_put_file(&model, model.root_id, "w.txt", "remote", 6U, 1000, id) == 0);
		CHECK(cl_model_put_file(&model, model.root_id, "d.txt", "old", 3U, 1000, id) == 0);
		(void)snprintf(name, sizeof(name), "power-%d", kind);
		(void)fflush(stdout);
		child = fork();
		CHECK(child >= 0);
		if (child == 0) {
			env_open(&env, base, name, &model);
			env_round(&env);
			if (kind <= 1) {
				CHECK(fake_open(env.session, "w.txt", 0U, &file) == 0);
				CHECK(fake_write(file, 0U, kind == 0 ? "loc" : "rem", 3U) == 0);
				fake_flush(file);
			} else if (kind == 2) {
				CHECK(fake_create(env.session, "n.txt", &file) == 0);
				CHECK(fake_write(file, 0U, "fresh", 5U) == 0);
				fake_flush(file);
			} else if (kind == 3) {
				CHECK(fake_open(env.session, "w.txt", USERFS_OPEN_TRUNCATE, &file) == 0);
			} else {
				/* Saved over d.txt, partly, not at all or wholly written. */
				CHECK(fake_create(env.session, "t.tmp", &file) == 0);
				if (kind != 5) {
					CHECK(fake_write(file, 0U, kind == 4 ? "ne" : "new", kind == 4 ? 2U : 3U) == 0);
					fake_flush(file);
				}
				CHECK(fake_rename(env.session, "t.tmp", "d.txt", 0U, NULL) == 0);
			}
			(void)raise(SIGKILL);
			_exit(0);
		}
		CHECK(waitpid(child, &status, 0) == child);
		CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

		test_boot = "boot2";
		env_open(&env, base, name, &model);
		env_round(&env);
		wait_settled(&env);
		send_and_round(&env);
		expect_model(&model, model.root_id, "w.txt", "remote");
		expect_model(&model, model.root_id, "d.txt", "old");
		expect_file(&env, "d.txt", "old");
		if (kind == 0) {
			CHECK(restored_copies(&model, "locote") == 1U);
			CHECK(live_at_root(&model) == 3U);
		} else if (kind == 2) {
			expect_model(&model, model.root_id, "n.txt", "fresh");
			CHECK(restored_copies(&model, NULL) == 0U);
			CHECK(live_at_root(&model) == 3U);
		} else if (kind == 4 || kind == 6) {
			CHECK(restored_copies(&model, kind == 4 ? "ne" : "new") == 1U);
			CHECK(live_at_root(&model) == 3U);
			expect_gone(&env, "t.tmp");
		} else {
			CHECK(restored_copies(&model, NULL) == 0U);
			CHECK(live_at_root(&model) == 2U);
		}
		env_close(&env);
		test_boot = "boot1";
		cl_model_destroy(&model);
	}
}

/*
 * A thing saved by rename again and again, without the network, while the last
 * save settles or goes up, or beside a waiting change of the target: the last
 * content arrives under the name, nothing beside it; then removed or renamed.
 */
static void
test_saved_by_rename_again(
	const char *base)
{
	static const char *const saves[] = { "v1", "v2 two", "v3" };
	struct cl_model model;
	struct cl_model_fault fault;
	struct env env;
	struct cl_model_item item;
	char name[64];
	char id[128];
	const char *last;
	int state;
	int then;
	int save;

	for (state = 0; state < 4; state++) {
		for (then = 0; then < 3; then++) {
			cl_model_init(&model, 'q', 0, 0, 0U);
			CHECK(cl_model_put_file(&model, model.root_id, "d.txt", "old", 3U, 1000, id) == 0);
			(void)snprintf(name, sizeof(name), "again-%d-%d", state, then);
			env_open(&env, base, name, &model);
			env_round(&env);
			if (state == 3) {
				/* S at the service and D with a waiting change. */
				program_create(&env, "s.tmp", "source");
				wait_settled(&env);
				send_and_round(&env);
				program_write(&env, "d.txt", USERFS_OPEN_TRUNCATE, 0U, "pending");
				wait_settled(&env);
				CHECK(fake_rename(env.session, "s.tmp", "d.txt", 0U, NULL) == 0);
				last = "source";
			} else {
				if (state == 1)
					set_slow(1);
				for (save = 0; save < 3; save++) {
					program_create(&env, "t.tmp", saves[save]);
					if (state == 1 && save == 0)
						wait_hashing(1);
					CHECK(fake_rename(env.session, "t.tmp", "d.txt", 0U, NULL) == 0);
					expect_file(&env, "d.txt", saves[save]);
					if (state == 2 && save == 0) {
						/* Accepted, the answer lost: the change is in doubt. */
						wait_settled(&env);
						memset(&fault, 0, sizeof(fault));
						fault.active = 1;
						fault.op_filter = 2;
						fault.kind = CL_MODEL_FAULT_CUT_AFTER;
						cl_model_add_fault(&model, &fault);
						send_once(&env);
						cl_model_clear_faults(&model);
					}
				}
				set_slow(0);
				last = saves[2];
			}
			wait_settled(&env);
			expect_file(&env, "d.txt", last);
			expect_gone(&env, "t.tmp");
			if (then == 1)
				CHECK(fake_unlink(env.session, "d.txt") == 0);
			else if (then == 2)
				CHECK(fake_rename(env.session, "d.txt", "e.txt", 0U, NULL) == 0);
			send_and_round(&env);
			send_and_round(&env);
			if (then == 1) {
				expect_gone(&env, "d.txt");
				CHECK(live_at_root(&model) == 0U);
				if (state != 3) {
					CHECK(cl_model_get_item(&model, id, &item) == 0);
					CHECK(item.trashed != 0);
					free(item.bytes);
				}
			} else {
				expect_file(&env, then == 2 ? "e.txt" : "d.txt", last);
				expect_model(&model, model.root_id, then == 2 ? "e.txt" : "d.txt", last);
				CHECK(live_at_root(&model) == 1U);
				if (state != 3)
					expect_content(&model, id, last);
			}
			env_close(&env);
			cl_model_destroy(&model);
		}
	}
}

/*
 * A file at the service saved onto one that is only being made there, in each
 * state of the making: its bytes are under the name once, nothing beside.
 */
static void
test_replaced_thing_goes_up(
	const char *base)
{
	struct cl_model model;
	struct cl_model_fault fault;
	struct env env;
	char name[64];
	char id[128];
	int state;

	for (state = 0; state < 3; state++) {
		cl_model_init(&model, 'q', 0, 0, 0U);
		CHECK(cl_model_put_file(&model, model.root_id, "s.tmp", "source", 6U, 1000, id) == 0);
		(void)snprintf(name, sizeof(name), "goes-up-%d", state);
		env_open(&env, base, name, &model);
		env_round(&env);
		program_create(&env, "d.txt", "made");
		wait_settled(&env);
		if (state != 0) {
			memset(&fault, 0, sizeof(fault));
			fault.active = 1;
			fault.op_filter = 1;
			fault.kind = state == 1 ? CL_MODEL_FAULT_CUT_AFTER : CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &fault);
			send_once(&env);
			cl_model_clear_faults(&model);
		}
		CHECK(fake_rename(env.session, "s.tmp", "d.txt", 0U, NULL) == 0);
		expect_file(&env, "d.txt", "source");
		send_and_round(&env);
		send_and_round(&env);
		expect_file(&env, "d.txt", "source");
		expect_model(&model, model.root_id, "d.txt", "source");
		expect_content(&model, id, "source");
		CHECK(live_at_root(&model) == 1U);
		env_close(&env);
		cl_model_destroy(&model);
	}
}

/*
 * A program writes a file, the service's content changes, and another program
 * opens the name and writes: both contents are kept, in every order of the
 * writes and closes.
 */
static void
test_two_writers_after_change_there(
	const char *base)
{
	static const char *const orders[] = { "abAB", "abBA", "aAbB", "baBA", "baAB", "bBaA" };
	struct cl_model model;
	struct env env;
	struct fake_file *first;
	struct fake_file *second;
	const char *step;
	char bytes[64];
	char name[64];
	char id[128];
	size_t got;
	size_t order;
	int early;
	int lost;
	char shared[6];

	for (early = 0; early < 2; early++) {
		for (order = 0U; order < sizeof(orders) / sizeof(orders[0]); order++) {
			cl_model_init(&model, 'q', 0, 0, 0U);
			CHECK(cl_model_put_file(&model, model.root_id, "a.txt", "one", 3U, 1000, id) == 0);
			(void)snprintf(name, sizeof(name), "two-there-%d-%zu", early, order);
			env_open(&env, base, name, &model);
			env_round(&env);
			CHECK(fake_open(env.session, "a.txt", 0U, &first) == 0);
			/* A has every byte before the change: it read, or wrote, then. */
			if (early != 0) {
				CHECK(fake_write(first, 0U, "EARLY", 5U) == 0);
			} else {
				CHECK(fake_read(first, 0U, bytes, sizeof(bytes), &got) == 0);
				CHECK(got == 3U);
			}
			CHECK(cl_model_update_file(&model, id, "remote2", 7U, 2000) == 0);
			env_round(&env);
			CHECK(fake_open(env.session, "a.txt", 0U, &second) == 0);
			for (step = orders[order]; *step != '\0'; step++) {
				if (*step == 'a')
					CHECK(fake_write(first, 0U, "AAAAA", 5U) == 0);
				else if (*step == 'b')
					CHECK(fake_write(second, 0U, "BB", 2U) == 0);
				else if (*step == 'A')
					fake_close(first);
				else
					fake_close(second);
			}
			wait_settled(&env);
			send_and_round(&env);
			send_and_round(&env);
			/*
			 * A writing before the change holds the name, so B opens
			 * A's file and writes into it; the service keeps its
			 * bytes beside.  Else each writes a file of its own.
			 */
			if (early != 0) {
				(void)memcpy(shared, "EARLY", sizeof(shared));
				for (step = orders[order]; *step != '\0'; step++) {
					if (*step == 'a')
						(void)memcpy(shared, "AAAAA", 5U);
					else if (*step == 'b')
						(void)memcpy(shared, "BB", 2U);
				}
				lost = cl_model_has_bytes(&model, shared, 5U) == 0 || cl_model_has_bytes(&model, "remote2", 7U) == 0;
			} else {
				lost = cl_model_has_bytes(&model, "AAAAA", 5U) == 0 || cl_model_has_bytes(&model, "BBmote2", 7U) == 0;
			}
			if (lost != 0) {
				fprintf(stderr, "%s: a content is lost\n", name);
				exit(1);
			}
			env_close(&env);
			cl_model_destroy(&model);
		}
	}
}

/*
 * A settle that failed for want of room, then the file read, written, emptied
 * or the daemon killed, then written again while room was made with the file
 * open: every content sent is one a close left.
 */
static void
test_opened_after_failed_finish(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct env next;
	struct env *now;
	struct fake_file *file;
	char name[64];
	char id[128];
	int kind;

	for (kind = 0; kind < 4; kind++) {
		cl_model_init(&model, 'q', 0, 0, 0U);
		CHECK(cl_model_put_file(&model, model.root_id, "f.txt", "old", 3U, 1000, id) == 0);
		(void)snprintf(name, sizeof(name), "after-failed-%d", kind);
		env_open(&env, base, name, &model);
		env_round(&env);
		now = &env;
		set_link_error(ENOSPC);
		program_write(&env, "f.txt", 0U, 0U, "full disk");
		if (kind == 0) {
			expect_file(&env, "f.txt", "full disk");
		} else if (kind == 1) {
			program_write(&env, "f.txt", 0U, 0U, "FULL");
		} else if (kind == 2) {
			CHECK(fake_open(env.session, "f.txt", USERFS_OPEN_TRUNCATE, &file) == ENOSPC);
		} else {
			env_kill(&env);
			userfs_session_close(env.session);
			env_open(&next, base, name, &model);
			now = &next;
		}
		CHECK(unsettled(now) != 0);
		CHECK(fake_open(now->session, "f.txt", 0U, &file) == 0);
		set_link_error(0);
		advance_settles(now, 301000LL);
		CHECK(fake_write(file, 0U, "XX", 2U) == 0);
		fake_close(file);
		wait_settled(now);
		send_and_round(now);
		expect_model(&model, model.root_id, "f.txt", kind == 1 ? "XXLL disk" : "XXll disk");
		CHECK(live_at_root(&model) == 1U);
		env_close(now);
		cl_model_destroy(&model);
	}
}

/* The rest of the ways a program and the service cross. */
static void
test_crossed_writes(
	const char *base)
{
	struct cl_model model;
	struct cl_model_fault fault;
	struct env env;
	struct fake_file *file;
	struct fake_file *other;
	char id[128];
	char gone_id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "d.txt", "old", 3U, 1000, id) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "a.txt", "one", 3U, 1000, gone_id) == 0);
	env_open(&env, base, "crossed", &model);
	env_round(&env);

	/* Replaced while open, then written: the write goes nowhere. */
	CHECK(fake_open(env.session, "d.txt", 0U, &file) == 0);
	program_create(&env, "t.tmp", "new");
	CHECK(fake_rename(env.session, "t.tmp", "d.txt", 0U, NULL) == 0);
	CHECK(fake_write(file, 0U, "zzz", 3U) == 0);
	fake_close(file);
	wait_settled(&env);
	send_and_round(&env);
	expect_file(&env, "d.txt", "new");
	expect_model(&model, model.root_id, "d.txt", "new");

	/* Written twice on one open, at two places. */
	CHECK(fake_open(env.session, "d.txt", 0U, &other) == 0);
	CHECK(fake_write(other, 0U, "ab", 2U) == 0);
	fake_flush(other);
	CHECK(fake_write(other, 2U, "cd", 2U) == 0);
	fake_close(other);
	wait_settled(&env);
	send_and_round(&env);
	expect_model(&model, model.root_id, "d.txt", "abcd");

	/* Saved again while the first save goes up and its answer is lost. */
	program_write(&env, "d.txt", USERFS_OPEN_TRUNCATE, 0U, "first");
	wait_settled(&env);
	memset(&fault, 0, sizeof(fault));
	fault.active = 1;
	fault.op_filter = 2;
	fault.kind = CL_MODEL_FAULT_CUT_AFTER;
	cl_model_add_fault(&model, &fault);
	send_once(&env);
	cl_model_clear_faults(&model);
	program_write(&env, "d.txt", USERFS_OPEN_TRUNCATE, 0U, "second");
	wait_settled(&env);
	send_and_round(&env);
	send_and_round(&env);
	expect_model(&model, model.root_id, "d.txt", "second");
	CHECK(live_at_root(&model) == 2U);

	/* Removed at the service while written here: it is made again. */
	CHECK(fake_open(env.session, "a.txt", 0U, &file) == 0);
	CHECK(fake_write(file, 0U, "here", 4U) == 0);
	CHECK(cl_model_trash(&model, gone_id) == 0);
	env_round(&env);
	CHECK(fake_write(file, 4U, "!", 1U) == 0);
	fake_close(file);
	wait_settled(&env);
	send_and_round(&env);
	send_and_round(&env);
	expect_model(&model, model.root_id, "a.txt", "here!");
	expect_file(&env, "a.txt", "here!");
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * What mv does to take a file or folder out: all of it read, then removed; the
 * service's trash has it.  A link cannot be removed, a file that cannot be
 * read stays, and one changed there since stays too.
 */
static void
test_moved_out(
	const char *base)
{
	struct cl_model model;
	struct cl_model_fault fault;
	struct env env;
	struct fake_file *file;
	struct cl_model_item item;
	char bytes[64];
	char folder[128];
	char one[128];
	char two[128];
	char links[128];
	char link_id[128];
	char broken[128];
	char waiting[128];
	char changed[128];
	size_t got;

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_mkdir(&model, model.root_id, "f", folder) == 0);
	CHECK(cl_model_put_file(&model, folder, "1.txt", "one", 3U, 1000, one) == 0);
	CHECK(cl_model_put_file(&model, folder, "2.txt", "two", 3U, 1000, two) == 0);
	CHECK(cl_model_mkdir(&model, model.root_id, "l", links) == 0);
	CHECK(cl_model_put_file(&model, links, "doc", "", 0U, 1000, link_id) == 0);
	CHECK(cl_model_set_kind(&model, link_id, CL_DOCUMENT, "https://example.invalid/doc", 0) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "broken.txt", "broken", 6U, 1000, broken) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "w.txt", "before", 6U, 1000, waiting) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "c.txt", "mine", 4U, 1000, changed) == 0);
	env_open(&env, base, "moved-out", &model);
	env_round(&env);

	/* A folder of files: every file read and removed, then the folder. */
	expect_file(&env, "f/1.txt", "one");
	expect_file(&env, "f/2.txt", "two");
	CHECK(fake_unlink(env.session, "f/1.txt") == 0);
	CHECK(fake_unlink(env.session, "f/2.txt") == 0);
	CHECK(fake_rmdir(env.session, "f") == 0);

	/* A folder with a link stays. */
	CHECK(fake_unlink(env.session, "l/doc.url") == EPERM);
	CHECK(fake_rmdir(env.session, "l") == ENOTEMPTY);

	/* A file that cannot be read is not removed by mv. */
	memset(&fault, 0, sizeof(fault));
	fault.active = 1;
	fault.op_filter = 8;
	fault.sticky = 1;
	fault.kind = CL_MODEL_FAULT_OUTCOME;
	fault.outcome_kind = OL_FAILED;
	cl_model_add_fault(&model, &fault);
	CHECK(fake_open(env.session, "broken.txt", 0U, &file) == 0);
	CHECK(fake_read(file, 0U, bytes, sizeof(bytes), &got) != 0);
	fake_close(file);
	cl_model_clear_faults(&model);
	expect_size(&env, "broken.txt", 6U);

	/* A file with a waiting change: the bytes read are the new ones. */
	program_write(&env, "w.txt", USERFS_OPEN_TRUNCATE, 0U, "after");
	wait_settled(&env);
	expect_file(&env, "w.txt", "after");
	CHECK(fake_unlink(env.session, "w.txt") == 0);

	/* Changed there between the read and the removal: it stays. */
	expect_file(&env, "c.txt", "mine");
	CHECK(cl_model_update_file(&model, changed, "theirs", 6U, 3000) == 0);
	CHECK(fake_unlink(env.session, "c.txt") == 0);
	send_and_round(&env);
	send_and_round(&env);

	CHECK(cl_model_get_item(&model, one, &item) == 0);
	CHECK(item.trashed != 0);
	free(item.bytes);
	CHECK(cl_model_get_item(&model, waiting, &item) == 0);
	CHECK(item.trashed != 0);
	free(item.bytes);
	expect_model(&model, model.root_id, "broken.txt", "broken");
	expect_model(&model, model.root_id, "c.txt", "theirs");
	expect_file(&env, "c.txt", "theirs");
	expect_gone(&env, "w.txt");
	expect_gone(&env, "f");
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * What mv does to bring files in: written, then closed; without room or the
 * network, or with a name the service does not take, the bytes stay here and
 * arrive when they can.
 */
static void
test_moved_in(
	const char *base)
{
	struct cl_model model;
	struct env env;

	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	env_open(&env, base, "moved-in", &model);
	env_round(&env);

	/* Without room, then with it. */
	set_link_error(ENOSPC);
	program_create(&env, "full.txt", "no room");
	expect_file(&env, "full.txt", "no room");
	CHECK(unsettled(&env) != 0);
	set_link_error(0);
	advance_settles(&env, 301000LL);
	wait_settled(&env);

	/* A name the service does not take: it waits, readable here. */
	program_create(&env, "a:b.txt", "named");
	wait_settled(&env);

	/* Without the network: made, written and not sent yet. */
	CHECK(fake_mkdir(env.session, "in") == 0);
	program_create(&env, "in/x.txt", "offline");
	wait_settled(&env);
	expect_file(&env, "a:b.txt", "named");
	expect_file(&env, "in/x.txt", "offline");
	send_and_round(&env);
	expect_model(&model, model.root_id, "full.txt", "no room");
	CHECK(cl_model_count_live(&model, model.root_id, "a:b.txt") == 0U);
	expect_file(&env, "a:b.txt", "named");
	CHECK(live_at_root(&model) == 2U);
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * The directory the writes go to cannot take a file: the write answers the
 * error and nothing changed; with room again it works.
 */
static void
test_disk_full_modify(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	char path[1024];
	char id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "f.txt", "kept", 4U, 1000, id) == 0);
	env_open(&env, base, "disk-full", &model);
	env_round(&env);
	expect_file(&env, "f.txt", "kept");
	(void)snprintf(path, sizeof(path), "%s/edit", env.dir);
	CHECK(chmod(path, 0500) == 0);
	CHECK(fake_open(env.session, "f.txt", 0U, &file) == 0);
	CHECK(fake_write(file, 0U, "lost", 4U) != 0);
	fake_close(file);
	CHECK(chmod(path, 0700) == 0);
	expect_file(&env, "f.txt", "kept");
	program_write(&env, "f.txt", 0U, 0U, "next");
	wait_settled(&env);
	send_and_round(&env);
	expect_model(&model, model.root_id, "f.txt", "next");
	env_close(&env);
	cl_model_destroy(&model);
}

/* Two names swapped by way of a third. */
static void
test_names_swapped(
	const char *base)
{
	struct cl_model model;
	struct env env;
	char name[64];
	char a_id[128];
	char b_id[128];
	int sent;

	for (sent = 0; sent < 2; sent++) {
		cl_model_init(&model, 'q', 0, 0, 0U);
		CHECK(cl_model_put_file(&model, model.root_id, "a", "A", 1U, 1000, a_id) == 0);
		CHECK(cl_model_put_file(&model, model.root_id, "b", "B", 1U, 1000, b_id) == 0);
		(void)snprintf(name, sizeof(name), "swapped-%d", sent);
		env_open(&env, base, name, &model);
		env_round(&env);
		CHECK(fake_rename(env.session, "a", "t", 0U, NULL) == 0);
		if (sent != 0)
			send_and_round(&env);
		CHECK(fake_rename(env.session, "b", "a", 0U, NULL) == 0);
		if (sent != 0)
			send_and_round(&env);
		CHECK(fake_rename(env.session, "t", "b", 0U, NULL) == 0);
		send_and_round(&env);
		send_and_round(&env);
		expect_model(&model, model.root_id, "a", "B");
		expect_model(&model, model.root_id, "b", "A");
		expect_content(&model, a_id, "A");
		expect_content(&model, b_id, "B");
		CHECK(live_at_root(&model) == 2U);
		expect_file(&env, "a", "B");
		expect_file(&env, "b", "A");
		env_close(&env);
		cl_model_destroy(&model);
	}
}

/* Twenty folders and three hundred files made, and the same tree arrives. */
static void
test_unpacked(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_model_item item;
	char path[64];
	char bytes[64];
	char file_name[32];
	char folder_name[32];
	unsigned folder;
	unsigned index;

	cl_model_init(&model, 'q', 0, 0, 0U);
	env_open(&env, base, "unpacked", &model);
	env_round(&env);
	for (folder = 0U; folder < 20U; folder++) {
		(void)snprintf(path, sizeof(path), "d%u", folder);
		CHECK(fake_mkdir(env.session, path) == 0);
		for (index = 0U; index < 15U; index++) {
			(void)snprintf(path, sizeof(path), "d%u/f%u", folder, index);
			(void)snprintf(bytes, sizeof(bytes), "file %u of %u", index, folder);
			program_create(&env, path, bytes);
		}
	}
	wait_settled(&env);
	send_and_round(&env);
	for (folder = 0U; folder < 20U; folder++) {
		(void)snprintf(folder_name, sizeof(folder_name), "d%u", folder);
		CHECK(cl_model_find_live(&model, model.root_id, folder_name, &item) == 0);
		for (index = 0U; index < 15U; index++) {
			(void)snprintf(file_name, sizeof(file_name), "f%u", index);
			(void)snprintf(bytes, sizeof(bytes), "file %u of %u", index, folder);
			expect_model(&model, item.id, file_name, bytes);
		}
		free(item.bytes);
	}
	CHECK(live_at_root(&model) == 20U);
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * After a program closes a file it wrote, its times stay as they were then,
 * through the settle, the send and the reading of the service: nothing the
 * user did changes them.
 */
static void
test_times_stay(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct userfs_attr before;
	struct userfs_attr after;
	static const char *const paths[] = { "n.txt", "w.txt", "d.txt" };
	char id[128];
	size_t path;
	int step;

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "w.txt", "remote", 6U, 1000, id) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "d.txt", "old", 3U, 1000, id) == 0);
	env_open(&env, base, "times-stay", &model);
	env_round(&env);
	program_create(&env, "n.txt", "made");
	program_write(&env, "w.txt", 0U, 0U, "written");
	program_create(&env, "t.tmp", "saved");
	CHECK(fake_rename(env.session, "t.tmp", "d.txt", 0U, NULL) == 0);
	for (path = 0U; path < sizeof(paths) / sizeof(paths[0]); path++) {
		CHECK(fake_stat(env.session, paths[path], &before) == 0);
		for (step = 0; step < 4; step++) {
			if (step == 1)
				wait_settled(&env);
			else if (step == 2)
				send_changes(&env);
			else if (step == 3)
				env_round(&env);
			CHECK(fake_stat(env.session, paths[path], &after) == 0);
			if (after.ctime != before.ctime || after.mtime != before.mtime) {
				fprintf(stderr, "%s step %d: times %lld %lld, not %lld %lld\n", paths[path], step,
				    (long long)after.mtime, (long long)after.ctime, (long long)before.mtime, (long long)before.ctime);
				exit(1);
			}
		}
	}
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * A daemon killed and started again gives the numbers the kernel still knows
 * to no other thing: a number from before answers ESTALE, the names answer.
 */
static void
test_numbers_after_restart(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct env next;
	struct userfs_attr folder;
	struct userfs_attr file;
	struct userfs_attr again;
	char folder_id[128];
	char id[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_mkdir(&model, model.root_id, "d", folder_id) == 0);
	CHECK(cl_model_put_file(&model, folder_id, "f.txt", "there", 5U, 1000, id) == 0);
	env_open(&env, base, "numbers", &model);
	env_round(&env);
	CHECK(fake_stat(env.session, "d", &folder) == 0);
	CHECK(fake_stat(env.session, "d/f.txt", &file) == 0);
	env_kill(&env);
	userfs_session_close(env.session);

	env_open(&next, base, "numbers", &model);
	env_round(&next);
	CHECK(fake_getattr(next.session, folder.node, &again) == ESTALE);
	CHECK(fake_getattr(next.session, file.node, &again) == ESTALE);
	CHECK(fake_stat(next.session, "d", &again) == 0);
	CHECK(again.node != folder.node && again.node != file.node);
	CHECK(fake_stat(next.session, "d/f.txt", &again) == 0);
	CHECK(again.node != folder.node && again.node != file.node);
	env_close(&next);
	cl_model_destroy(&model);
}

/*
 * One program of a random run: it works on its own names, three at the top
 * and two in its folder, and knows what each of them holds.
 */
struct program {
	struct env *env;
	uint64_t random;
	char who;
	unsigned serial;
	unsigned steps;
	int present[5];
	char expected[5][128];
	struct fake_file *held;
	int held_at;			/* the name the held file has; -1: none */
	char held_content[128];
};

static unsigned random_seed;		/* printed if the run ends in the middle */
static int random_skips_sync;		/* the random run alone: its power loss is a change of boot, not of the disk */

/* In place of the C library's, so the random run does not wait for the disk. */
int
fsync(
	int fd)
{
	if (random_skips_sync != 0)
		return 0;
	return (int)syscall(SYS_fsync, fd);
}

static void
random_report(void)
{
	if (random_seed != 0U)
		fprintf(stderr, "cloud-write: random seed %u (CLOUD_WRITE_FIRST=%u)\n", random_seed, random_seed);
}

static unsigned
random_below(
	uint64_t *state,
	unsigned below)
{
	*state ^= *state << 13;
	*state ^= *state >> 7;
	*state ^= *state << 17;
	return (unsigned)(*state % below);
}

static void
program_path(
	const struct program *program,
	int index,
	char path[32])
{
	if (index < 3)
		(void)snprintf(path, 32U, "%c%d", program->who, index);
	else
		(void)snprintf(path, 32U, "%cd/%d", program->who, index);
}

/* What bytes written at the start over the old ones leave. */
static void
random_over(
	char old[128],
	const char *bytes)
{
	char merged[128];
	size_t length;

	length = strlen(bytes);
	(void)snprintf(merged, sizeof(merged), "%s%s", bytes, strlen(old) > length ? old + length : "");
	(void)memcpy(old, merged, sizeof(merged));
}

static void
program_check(
	struct program *program,
	int index)
{
	char path[32];

	program_path(program, index, path);
	if (program->present[index] != 0)
		expect_file(program->env, path, program->expected[index]);
	else
		expect_gone(program->env, path);
}

/* One step of a program. */
static void
program_step(
	struct program *program)
{
	struct fake_file *file;
	char path[32];
	char other_path[32];
	char temporary[32];
	char bytes[64];
	char all[128];
	uint32_t flags;
	size_t got;
	int index;
	int other;
	int early;

	index = (int)random_below(&program->random, 5U);
	program_path(program, index, path);
	(void)snprintf(bytes, sizeof(bytes), "%c%u.%.*s", program->who, ++program->serial,
	    (int)random_below(&program->random, 20U), "abcdefghijklmnopqrst");
	switch (random_below(&program->random, 10U)) {
	case 0:
		/* Made. */
		if (program->present[index] != 0)
			break;
		CHECK(fake_create(program->env->session, path, &file) == 0);
		CHECK(fake_write(file, 0U, bytes, strlen(bytes)) == 0);
		if (random_below(&program->random, 3U) == 0U)
			CHECK(fake_sync(file) == 0);
		fake_close(file);
		program->present[index] = 1;
		(void)snprintf(program->expected[index], sizeof(program->expected[index]), "%s", bytes);
		break;
	case 1:
		/* Written over: from nothing, or at the start. */
		if (program->present[index] == 0)
			break;
		flags = random_below(&program->random, 2U) == 0U ? USERFS_OPEN_TRUNCATE : 0U;
		CHECK(fake_open(program->env->session, path, flags, &file) == 0);
		CHECK(fake_write(file, 0U, bytes, strlen(bytes)) == 0);
		if (random_below(&program->random, 3U) == 0U)
			fake_flush(file);
		fake_close(file);
		if (flags != 0U)
			program->expected[index][0] = '\0';
		random_over(program->expected[index], bytes);
		if (program->held != NULL && program->held_at == index)
			(void)memcpy(program->held_content, program->expected[index], sizeof(program->held_content));
		break;
	case 2:
		/* Saved by rename, before the close or after it. */
		(void)snprintf(temporary, sizeof(temporary), "%ct", program->who);
		early = random_below(&program->random, 2U) == 0U;
		CHECK(fake_create(program->env->session, temporary, &file) == 0);
		CHECK(fake_write(file, 0U, bytes, strlen(bytes)) == 0);
		if (early != 0)
			CHECK(fake_rename(program->env->session, temporary, path, 0U, NULL) == 0);
		fake_close(file);
		if (early == 0)
			CHECK(fake_rename(program->env->session, temporary, path, 0U, NULL) == 0);
		if (program->held != NULL && program->held_at == index)
			program->held_at = -1;
		program->present[index] = 1;
		(void)snprintf(program->expected[index], sizeof(program->expected[index]), "%s", bytes);
		break;
	case 3:
		/* Renamed. */
		other = (int)random_below(&program->random, 5U);
		if (program->present[index] == 0 || other == index)
			break;
		program_path(program, other, other_path);
		CHECK(fake_rename(program->env->session, path, other_path, 0U, NULL) == 0);
		if (program->held != NULL && program->held_at == other)
			program->held_at = -1;
		if (program->held != NULL && program->held_at == index)
			program->held_at = other;
		program->present[other] = 1;
		(void)memcpy(program->expected[other], program->expected[index], sizeof(program->expected[other]));
		program->present[index] = 0;
		break;
	case 4:
		/* Removed. */
		if (program->present[index] == 0)
			break;
		CHECK(fake_unlink(program->env->session, path) == 0);
		if (program->held != NULL && program->held_at == index)
			program->held_at = -1;
		program->present[index] = 0;
		break;
	case 5:
		/* Opened and kept; read whole, so a later write waits for no bytes. */
		if (program->held != NULL || program->present[index] == 0)
			break;
		CHECK(fake_open(program->env->session, path, 0U, &program->held) == 0);
		program->held_at = index;
		(void)memcpy(program->held_content, program->expected[index], sizeof(program->held_content));
		got = 0U;
		CHECK(fake_read(program->held, 0U, all, sizeof(all), &got) == 0);
		CHECK(got == strlen(program->held_content) && memcmp(all, program->held_content, got) == 0);
		break;
	case 6:
		if (program->held == NULL)
			break;
		CHECK(fake_write(program->held, 0U, bytes, strlen(bytes)) == 0);
		random_over(program->held_content, bytes);
		if (program->held_at >= 0)
			(void)memcpy(program->expected[program->held_at], program->held_content, sizeof(program->held_content));
		if (random_below(&program->random, 3U) == 0U)
			CHECK(fake_sync(program->held) == 0);
		break;
	case 7:
		if (program->held == NULL)
			break;
		fake_close(program->held);
		program->held = NULL;
		program->held_at = -1;
		break;
	default:
		program_check(program, index);
		break;
	}
}

static void *
program_run(
	void *argument)
{
	struct program *program;
	unsigned step;

	program = argument;
	for (step = 0U; step < program->steps; step++)
		program_step(program);
	return NULL;
}

/* Learns from the mount what each of a program's names holds now. */
static void
random_learn(
	struct program *program)
{
	struct userfs_attr attr;
	struct fake_file *file;
	char path[32];
	size_t got;
	int index;

	for (index = 0; index < 5; index++) {
		program_path(program, index, path);
		program->present[index] = fake_stat(program->env->session, path, &attr) == 0;
		if (program->present[index] == 0)
			continue;
		CHECK(fake_open(program->env->session, path, 0U, &file) == 0);
		got = 0U;
		CHECK(fake_read(file, 0U, program->expected[index], sizeof(program->expected[index]) - 1U, &got) == 0);
		program->expected[index][got] = '\0';
		fake_close(file);
	}
}

/*
 * The daemon dies between two steps, and the next one takes over; with the
 * machine down too (boot), what every name held is somewhere at the service.
 */
static void
random_restart(
	const char *base,
	const char *name,
	struct cl_model *model,
	struct env *env,
	struct program programs[2],
	const char *boot)
{
	char held[10][128];
	unsigned count;
	unsigned index;
	int thread;

	count = 0U;
	for (thread = 0; thread < 2; thread++) {
		for (index = 0U; index < 5U; index++) {
			if (programs[thread].present[index] != 0)
				(void)memcpy(held[count++], programs[thread].expected[index], sizeof(held[0]));
		}
	}
	env_kill(env);
	for (thread = 0; thread < 2; thread++) {
		if (programs[thread].held != NULL)
			fake_close(programs[thread].held);
		programs[thread].held = NULL;
		programs[thread].held_at = -1;
	}
	userfs_session_close(env->session);
	if (boot != NULL)
		test_boot = boot;
	env_open(env, base, name, model);
	if (boot == NULL)
		return;

	wait_settled(env);
	send_and_round(env);
	send_and_round(env);
	for (index = 0U; index < count; index++) {
		if (held[index][0] != '\0' && cl_model_has_bytes(model, held[index], strlen(held[index])) == 0) {
			fprintf(stderr, "%s: \"%s\" is nowhere\n", name, held[index]);
			exit(1);
		}
	}
	for (thread = 0; thread < 2; thread++)
		random_learn(&programs[thread]);
}

/* Live things straight inside a folder of the service. */
static size_t
live_inside(
	struct cl_model *model,
	const char *folder)
{
	size_t index;
	size_t live;

	live = 0U;
	(void)pthread_mutex_lock(&model->lock);
	for (index = 0U; index < model->item_count; index++) {
		if (model->items[index].used != 0 && model->items[index].trashed == 0 &&
		    strcmp(model->items[index].parent, folder) == 0)
			live++;
	}
	(void)pthread_mutex_unlock(&model->lock);
	return live;
}

/* One seed: two programs, three hundred steps, the daemon dying now and then. */
static void
random_run(
	const char *base,
	unsigned seed)
{
	struct cl_model model;
	struct cl_model_fault fault;
	struct cl_model_item item;
	struct env env;
	struct program programs[2];
	pthread_t threads[2];
	static char boots[16][32];
	uint64_t random;
	char name[64];
	char path[32];
	char file_name[16];
	size_t top;
	size_t inside;
	unsigned boot;
	unsigned round;
	unsigned pick;
	int thread;
	int index;

	random = 0x9e3779b97f4a7c15ULL * (seed + 1ULL);
	boot = 0U;
	cl_model_init(&model, 'q', 0, 0, 0U);
	(void)snprintf(name, sizeof(name), "random-%u", seed);
	env_open(&env, base, name, &model);
	env_round(&env);
	memset(programs, 0, sizeof(programs));
	for (thread = 0; thread < 2; thread++) {
		programs[thread].env = &env;
		programs[thread].who = thread == 0 ? 'x' : 'y';
		programs[thread].random = random ^ (0x1234567ULL * (unsigned)(thread + 1));
		programs[thread].steps = 10U;
		programs[thread].held_at = -1;
		(void)snprintf(path, sizeof(path), "%cd", programs[thread].who);
		CHECK(fake_mkdir(env.session, path) == 0);
	}

	/* Even seeds lose the machine now and then, not only the daemon. */
	for (round = 0U; round < 15U; round++) {
		for (thread = 0; thread < 2; thread++)
			CHECK(pthread_create(&threads[thread], NULL, program_run, &programs[thread]) == 0);
		for (thread = 0; thread < 2; thread++)
			CHECK(pthread_join(threads[thread], NULL) == 0);
		pick = random_below(&random, 100U);
		if (pick < 20U) {
			send_and_round(&env);
		} else if (pick < 30U) {
			env_round(&env);
		} else if (pick < 40U) {
			send_once(&env);
		} else if (pick < 48U) {
			memset(&fault, 0, sizeof(fault));
			fault.active = 1;
			fault.kind = CL_MODEL_FAULT_CUT_AFTER;
			cl_model_add_fault(&model, &fault);
			send_once(&env);
			cl_model_clear_faults(&model);
			/*
			 * Sent again before the programs go on: until then a thing
			 * made with no answer is not known to be ours, and shows even
			 * once a program has removed its own.
			 */
			send_and_round(&env);
		} else if (pick < 58U) {
			random_restart(base, name, &model, &env, programs, NULL);
		} else if (pick < 64U && seed % 2U == 0U && boot < 16U) {
			(void)snprintf(boots[boot], sizeof(boots[boot]), "boot-%u-%u", seed, boot);
			random_restart(base, name, &model, &env, programs, boots[boot]);
			boot++;
		}
	}

	for (thread = 0; thread < 2; thread++) {
		if (programs[thread].held != NULL)
			fake_close(programs[thread].held);
		programs[thread].held = NULL;
		for (index = 0; index < 5; index++)
			program_check(&programs[thread], index);
	}
	wait_settled(&env);
	for (round = 0U; round < 3U; round++)
		send_and_round(&env);

	/*
	 * The service has what the programs see; unless the machine went down
	 * (restored copies), nothing more.
	 */
	top = 2U;
	for (thread = 0; thread < 2; thread++) {
		(void)snprintf(path, sizeof(path), "%cd", programs[thread].who);
		CHECK(cl_model_find_live(&model, model.root_id, path, &item) == 0);
		inside = 0U;
		for (index = 0; index < 5; index++) {
			program_check(&programs[thread], index);
			if (programs[thread].present[index] == 0)
				continue;
			if (index < 3) {
				(void)snprintf(file_name, sizeof(file_name), "%c%d", programs[thread].who, index);
				expect_model(&model, model.root_id, file_name, programs[thread].expected[index]);
				top++;
			} else {
				(void)snprintf(file_name, sizeof(file_name), "%d", index);
				expect_model(&model, item.id, file_name, programs[thread].expected[index]);
				inside++;
			}
		}
		if (boot == 0U)
			CHECK(live_inside(&model, item.id) == inside);
		free(item.bytes);
	}
	if (boot == 0U)
		CHECK(live_at_root(&model) == top);
	env_close(&env);
	test_boot = "boot1";
	cl_model_destroy(&model);
}

/*
 * A file written, then renamed over a name just freed and removed before any
 * of it is sent, is gone at the service too: the removal carries the version
 * the waiting content will leave there.
 */
static void
test_removed_after_rename(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct userfs_attr attr;
	char first[128];
	char second[128];

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "a.txt", "first", 5U, 1000, first) == 0);
	CHECK(cl_model_put_file(&model, model.root_id, "c.txt", "other", 5U, 1000, second) == 0);
	env_open(&env, base, "removed-after-rename", &model);
	env_round(&env);
	program_write(&env, "a.txt", 0U, 0U, "again");
	wait_settled(&env);
	CHECK(fake_unlink(env.session, "c.txt") == 0);
	CHECK(fake_rename(env.session, "a.txt", "c.txt", 0U, NULL) == 0);
	CHECK(fake_unlink(env.session, "c.txt") == 0);
	send_and_round(&env);
	send_and_round(&env);
	CHECK(fake_stat(env.session, "a.txt", &attr) == ENOENT);
	CHECK(fake_stat(env.session, "c.txt", &attr) == ENOENT);
	CHECK(cl_model_count_live(&model, model.root_id, "a.txt") == 0U);
	CHECK(cl_model_count_live(&model, model.root_id, "c.txt") == 0U);
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * A new file made with no answer is listed by a round before it is known to be
 * ours, under a number of its own.  Once it is known, the name keeps the
 * number a program's content is on, so no second content of it is opened on
 * the same file.
 */
static void
test_known_after_listed(
	const char *base)
{
	struct cl_model model;
	struct cl_model_fault fault;
	struct env env;
	struct fake_file *held;
	struct fake_file *again;
	struct userfs_attr first;
	struct userfs_attr after;
	char name[64];
	char bytes[16];
	size_t got;
	int writing;

	for (writing = 0; writing < 2; writing++) {
		cl_model_init(&model, 'q', 0, 0, 0U);
		(void)snprintf(name, sizeof(name), "known-after-listed-%d", writing);
		env_open(&env, base, name, &model);
		env_round(&env);
		memset(&fault, 0, sizeof(fault));
		fault.active = 1;
		fault.op_filter = 1;
		fault.kind = CL_MODEL_FAULT_CUT_AFTER;
		cl_model_add_fault(&model, &fault);
		program_create(&env, "n.txt", "one");
		wait_settled(&env);
		CHECK(fake_open(env.session, "n.txt", 0U, &held) == 0);
		CHECK(fake_stat(env.session, "n.txt", &first) == 0);
		if (writing != 0)
			CHECK(fake_write(held, 0U, "two", 3U) == 0);
		send_once(&env);
		env_round(&env);
		send_and_round(&env);
		CHECK(fake_stat(env.session, "n.txt", &after) == 0);
		CHECK(after.node == first.node);
		CHECK(fake_open(env.session, "n.txt", 0U, &again) == 0);
		got = 0U;
		CHECK(fake_read(again, 0U, bytes, sizeof(bytes), &got) == 0);
		CHECK(got == 3U && memcmp(bytes, writing != 0 ? "two" : "one", 3U) == 0);
		fake_close(again);
		fake_close(held);
		wait_settled(&env);
		send_and_round(&env);
		send_and_round(&env);
		expect_file(&env, "n.txt", writing != 0 ? "two" : "one");
		expect_model(&model, model.root_id, "n.txt", writing != 0 ? "two" : "one");
		env_close(&env);
		cl_model_destroy(&model);
	}
}

/*
 * The order an unpacking program uses: written and closed, then renamed and
 * given a time while its bytes are still being stored.  What came after the
 * close stays once they are stored and sent.
 */
static void
test_changed_while_stored(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct cl_model_item item;
	struct userfs_attr given;
	struct userfs_attr after;
	char name[64];
	char id[128];
	int existing;
	int round;

	for (existing = 0; existing < 2; existing++) {
		cl_model_init(&model, 'q', 0, 0, 0U);
		if (existing != 0)
			CHECK(cl_model_put_file(&model, model.root_id, "f.txt", "old", 3U, 1000, id) == 0);
		(void)snprintf(name, sizeof(name), "changed-while-stored-%d", existing);
		env_open(&env, base, name, &model);
		env_round(&env);

		set_slow(1);
		if (existing != 0)
			program_write(&env, "f.txt", USERFS_OPEN_TRUNCATE, 0U, "packed");
		else
			program_create(&env, "f.txt", "packed");
		wait_hashing(1);
		CHECK(fake_rename(env.session, "f.txt", "g.txt", 0U, NULL) == 0);
		CHECK(fake_set_time(env.session, "g.txt", 5000) == 0);
		CHECK(fake_stat(env.session, "g.txt", &given) == 0);
		CHECK(given.mtime == 5000);
		set_slow(0);
		wait_settled(&env);
		for (round = 0; round < 3; round++) {
			CHECK(fake_stat(env.session, "g.txt", &after) == 0);
			CHECK(after.mtime == 5000 && after.ctime == given.ctime && after.size == 6U);
			expect_gone(&env, "f.txt");
			send_and_round(&env);
		}
		expect_file(&env, "g.txt", "packed");
		expect_model(&model, model.root_id, "g.txt", "packed");
		CHECK(cl_model_count_live(&model, model.root_id, "f.txt") == 0U);
		CHECK(cl_model_find_live(&model, model.root_id, "g.txt", &item) == 0);
		CHECK(item.modified == 5000);
		free(item.bytes);
		env_close(&env);
		cl_model_destroy(&model);
	}
}

/*
 * Two programs at random, two hundred seeds from CLOUD_WRITE_FIRST (1).
 */
static void
test_random_programs(
	const char *base)
{
	const char *first_text;
	unsigned first;
	unsigned seed;

	first_text = getenv("CLOUD_WRITE_FIRST");
	first = first_text != NULL ? (unsigned)strtoul(first_text, NULL, 10) : 1U;
	CHECK(first > 0U);
	CHECK(atexit(random_report) == 0);
	random_skips_sync = 1;
	printf("cloud-write: random seeds %u to %u\n", first, first + 199U);
	for (seed = first; seed < first + 200U; seed++) {
		random_seed = seed;
		random_run(base, seed);
	}
	random_seed = 0U;
}

/*
 * A save by rename keeps the number the name got from the rename through the
 * settle and the send, so a program that looked it up can go on using it.
 */
static void
test_number_kept(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *file;
	struct fake_file *old;
	struct userfs_attr renamed;
	struct userfs_attr after;
	char name[64];
	char id[128];
	int held;

	for (held = 0; held < 2; held++) {
		cl_model_init(&model, 'q', 0, 0, 0U);
		CHECK(cl_model_put_file(&model, model.root_id, "d.txt", "old", 3U, 1000, id) == 0);
		(void)snprintf(name, sizeof(name), "number-kept-%d", held);
		env_open(&env, base, name, &model);
		env_round(&env);
		old = NULL;
		if (held != 0)
			CHECK(fake_open(env.session, "d.txt", 0U, &old) == 0);
		CHECK(fake_create(env.session, "t.tmp", &file) == 0);
		CHECK(fake_write(file, 0U, "new", 3U) == 0);
		CHECK(fake_rename(env.session, "t.tmp", "d.txt", 0U, NULL) == 0);
		CHECK(fake_stat(env.session, "d.txt", &renamed) == 0);
		fake_close(file);
		wait_settled(&env);
		CHECK(fake_stat(env.session, "d.txt", &after) == 0);
		CHECK(after.node == renamed.node);
		CHECK(fake_getattr(env.session, renamed.node, &after) == 0);
		send_and_round(&env);
		send_and_round(&env);
		CHECK(fake_stat(env.session, "d.txt", &after) == 0);
		CHECK(after.node == renamed.node);
		expect_file(&env, "d.txt", "new");
		if (old != NULL)
			fake_close(old);
		env_close(&env);
		cl_model_destroy(&model);
	}
}

/*
 * A file open while a change of it waits keeps its number when the service is
 * read again; a change there meanwhile still ends in both contents kept, and
 * once nothing waits, a change there gives the name a new number again.
 */
static void
test_changed_there_while_waiting(
	const char *base)
{
	struct cl_model model;
	struct env env;
	struct fake_file *held;
	struct userfs_attr attr;
	char bytes[64];
	char id[128];
	uint64_t node;
	size_t got;

	cl_model_init(&model, 'q', 0, 0, 0U);
	CHECK(cl_model_put_file(&model, model.root_id, "f.txt", "one", 3U, 1000, id) == 0);
	env_open(&env, base, "changed-while-waiting", &model);
	env_round(&env);
	program_write(&env, "f.txt", USERFS_OPEN_TRUNCATE, 0U, "mine");
	wait_settled(&env);
	CHECK(fake_open(env.session, "f.txt", 0U, &held) == 0);
	CHECK(fake_read(held, 0U, bytes, sizeof(bytes), &got) == 0);
	node = fake_node(held);

	/* Changed there while the change waits: ours stays under the name. */
	CHECK(cl_model_update_file(&model, id, "theirs", 6U, 3000) == 0);
	env_round(&env);
	CHECK(fake_stat(env.session, "f.txt", &attr) == 0);
	CHECK(attr.node == node);
	expect_file(&env, "f.txt", "mine");

	/* Sent: a conflict, and both are kept. */
	send_and_round(&env);
	send_and_round(&env);
	expect_model(&model, model.root_id, "f.txt", "theirs");
	CHECK(cl_model_has_bytes(&model, "mine", 4U) != 0);
	CHECK(live_at_root(&model) == 2U);
	expect_file(&env, "f.txt", "theirs");
	CHECK(fake_stat(env.session, "f.txt", &attr) == 0);
	CHECK(attr.node != node);
	fake_close(held);

	/* Our own send keeps the number; a later change there renews it. */
	program_write(&env, "f.txt", USERFS_OPEN_TRUNCATE, 0U, "again");
	wait_settled(&env);
	CHECK(fake_open(env.session, "f.txt", 0U, &held) == 0);
	CHECK(fake_read(held, 0U, bytes, sizeof(bytes), &got) == 0);
	node = fake_node(held);
	send_and_round(&env);
	send_and_round(&env);
	expect_model(&model, model.root_id, "f.txt", "again");
	CHECK(fake_stat(env.session, "f.txt", &attr) == 0);
	CHECK(attr.node == node);
	CHECK(cl_model_update_file(&model, id, "later", 5U, 4000) == 0);
	env_round(&env);
	CHECK(fake_stat(env.session, "f.txt", &attr) == 0);
	CHECK(attr.node != node);
	expect_file(&env, "f.txt", "later");
	fake_close(held);
	env_close(&env);
	cl_model_destroy(&model);
}

int
main(
	int argc,
	char **argv)
{
	const char *base;

	CHECK(argc == 2);
	base = argv[1];
	CHECK(mkdir(base, 0700) == 0);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	test_each_line_killed(base);
	printf("cloud-write: each_line_killed ok\n");
	test_written_while_dead(base);
	printf("cloud-write: written_while_dead ok\n");
	test_appended_while_sending(base);
	printf("cloud-write: appended_while_sending ok\n");
	test_opened_while_finishing(base);
	printf("cloud-write: opened_while_finishing ok\n");
	test_settle_thread_waits(base);
	printf("cloud-write: settle_thread_waits ok\n");
	test_settle_fails(base);
	printf("cloud-write: settle_fails ok\n");
	test_truncate(base);
	printf("cloud-write: truncate ok\n");
	test_set_time(base);
	printf("cloud-write: set_time ok\n");
	test_names(base);
	printf("cloud-write: names ok\n");
	test_unlinked_then_written(base);
	printf("cloud-write: unlinked_then_written ok\n");
	test_made_but_unsure_then_removed(base);
	printf("cloud-write: made_but_unsure_then_removed ok\n");
	test_renamed_while_open(base);
	printf("cloud-write: renamed_while_open ok\n");
	test_saved_by_rename(base);
	printf("cloud-write: saved_by_rename ok\n");
	test_replaced_and_moved_on(base);
	printf("cloud-write: replaced_and_moved_on ok\n");
	test_killed_after_the_move(base);
	printf("cloud-write: killed_after_the_move ok\n");
	test_killed_between_name_and_move(base);
	printf("cloud-write: killed_between_name_and_move ok\n");
	test_renamed_before_the_close(base);
	printf("cloud-write: renamed_before_the_close ok\n");
	test_folder_over_empty_folder(base);
	printf("cloud-write: folder_over_empty_folder ok\n");
	test_two_writers_after_rename(base);
	printf("cloud-write: two_writers_after_rename ok\n");
	test_killed_in_rename(base);
	printf("cloud-write: killed_in_rename ok\n");
	test_power_lost_while_writing(base);
	printf("cloud-write: power_lost_while_writing ok\n");
	test_saved_by_rename_again(base);
	printf("cloud-write: saved_by_rename_again ok\n");
	test_replaced_thing_goes_up(base);
	printf("cloud-write: replaced_thing_goes_up ok\n");
	test_two_writers_after_change_there(base);
	printf("cloud-write: two_writers_after_change_there ok\n");
	test_opened_after_failed_finish(base);
	printf("cloud-write: opened_after_failed_finish ok\n");
	test_crossed_writes(base);
	printf("cloud-write: crossed_writes ok\n");
	test_moved_out(base);
	printf("cloud-write: moved_out ok\n");
	test_moved_in(base);
	printf("cloud-write: moved_in ok\n");
	test_disk_full_modify(base);
	printf("cloud-write: disk_full_modify ok\n");
	test_names_swapped(base);
	printf("cloud-write: names_swapped ok\n");
	test_unpacked(base);
	printf("cloud-write: unpacked ok\n");
	test_number_kept(base);
	printf("cloud-write: number_kept ok\n");
	test_changed_there_while_waiting(base);
	printf("cloud-write: changed_there_while_waiting ok\n");
	test_times_stay(base);
	printf("cloud-write: times_stay ok\n");
	test_numbers_after_restart(base);
	printf("cloud-write: numbers_after_restart ok\n");
	test_removed_after_rename(base);
	printf("cloud-write: removed_after_rename ok\n");
	test_known_after_listed(base);
	printf("cloud-write: known_after_listed ok\n");
	test_changed_while_stored(base);
	printf("cloud-write: changed_while_stored ok\n");
	test_random_programs(base);
	printf("cloud-write: random_programs ok\n");

	printf("cloud-write: PASS\n");
	return 0;
}
