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
static void test_hash(int descriptor, uint64_t size, struct ol_cancel *cancel, char version[513], char sha256[65], int *error);
static void env_open(struct env *env, const char *base, const char *name, struct cl_model *model);
static void env_close(struct env *env);
static void env_kill(struct env *env);
static void env_round(struct env *env);
static int restored_none(void *context, const struct cl_write *write, char fresh[64], char name[256]);
static void send_changes(struct env *env);
static int unsettled(struct env *env);
static void wait_settled(struct env *env);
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
static void test_settle_fails(const char *base);
static void test_truncate(const char *base);
static void test_set_time(const char *base);
static void send_once(struct env *env);
static void expect_gone(struct env *env, const char *path);
static void test_names(const char *base);
static void test_unlinked_then_written(const char *base);
static void test_made_but_unsure_then_removed(const char *base);
static void test_renamed_while_open(const char *base);
static void scenario(struct env *env, int acks);
static void ack(int acks, const char *name, const char *bytes);
static void check_after_kill(const char *base, const char *name, struct cl_model *model, const char *acks);
static void test_each_line_killed(const char *base);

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
	env->options.boot = "boot1";
	env->options.damaged = damaged;
	cl_mount_store_options(env->account, &env->options);
	real_hash = env->options.hash;
	env->options.hash = test_hash;
	CHECK(cl_store_open(&env->options, &env->store) == 0);
	CHECK(cl_store_recover(env->store, restored_none, NULL) == 0);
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

static int
restored_none(
	void *context,
	const struct cl_write *write,
	char fresh[64],
	char name[256])
{
	(void)context;
	(void)write;
	(void)fresh;
	(void)name;
	return 0;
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

/* Waits, five seconds at most, until every write is settled. */
static void
wait_settled(
	struct env *env)
{
	int tries;

	for (tries = 0; tries < 500; tries++) {
		if (unsettled(env) == 0)
			return;
		(void)usleep(10000U);
	}
	CHECK(0 && "a write was not settled");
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

	CHECK(fake_open(env->session, path, 0U, &file) == 0);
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
	test_advance(301000LL);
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
		for (skip = 0; skip < 3; skip++) {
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
				stop_skip = skip;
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
				check_after_kill(base, name, &model, acks);
			}
			cl_model_destroy(&model);
		}
	}
	printf("cloud-write: each_line_killed: %u kills\n", killed);
	CHECK(killed >= 30U);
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

	printf("cloud-write: PASS\n");
	return 0;
}
