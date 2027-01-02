/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for the cloudsync engine foundation: remote.h, account.[ch],
 * and engine.[ch] against tests/cloud-remote-model.[ch] and real ol_db,
 * ol_queue, ol_sync_run, and cl_store.
 */

#include "tests/cloud-remote-model.h"
#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/hash.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

static pthread_mutex_t g_clock_lock = PTHREAD_MUTEX_INITIALIZER;
static int64_t g_fake_wall = 1700000000LL;
static int64_t g_fake_mono = 100000LL;
static char g_eng_stop_tag[64];
static int g_eng_stop_skip;
static char g_eng_fail_tag[64];
static int g_eng_fail_err;
static int g_skip_fsync;
static int g_store_sha_versions;
static void (*g_moved_extra)(void *context, const char *from, const char *to);

#ifdef CL_ENGINE_TEST_HOOKS

void
cl_engine_test_stop_hook(const char *tag)
{
	if (g_eng_stop_tag[0] != '\0' && tag != NULL && strcmp(g_eng_stop_tag, tag) == 0) {
		if (g_eng_stop_skip > 0) {
			g_eng_stop_skip--;
			return;
		}
		raise(SIGKILL);
	}
}

int
cl_engine_test_fail_hook(const char *tag)
{
	if (g_eng_fail_tag[0] != '\0' && tag != NULL && strcmp(g_eng_fail_tag, tag) == 0) {
		int err;

		err = g_eng_fail_err;
		g_eng_fail_tag[0] = '\0';
		g_eng_fail_err = 0;
		return err;
	}
	return 0;
}
#endif

#ifdef OL_DB_TEST_HOOKS
ssize_t
ol_db_test_pwrite(int fd, const void *buf, size_t count, off_t offset)
{
	return pwrite(fd, buf, count, offset);
}

int
ol_db_test_fsync(int fd)
{
	if (g_skip_fsync != 0)
		return 0;
	return fsync(fd);
}

int
ol_db_test_ftruncate(int fd, off_t length)
{
	return ftruncate(fd, length);
}

int
ol_db_test_rename(const char *old_path, const char *new_path)
{
	return rename(old_path, new_path);
}

void
ol_db_test_compact_stage(int stage)
{
	(void)stage;
}
#endif

#ifdef CL_STORE_TEST_HOOKS
void
cl_store_test_stop_hook(const char *tag)
{
	(void)tag;
}

int
cl_store_test_fsync(int fd)
{
	if (g_skip_fsync != 0)
		return 0;
	return fsync(fd);
}

int
cl_store_test_link(const char *oldpath, const char *newpath)
{
	return link(oldpath, newpath);
}

int
cl_store_test_rename(const char *oldpath, const char *newpath)
{
	return rename(oldpath, newpath);
}

int
cl_store_test_unlink(const char *path)
{
	return unlink(path);
}

int
cl_store_test_statvfs(const char *path, struct statvfs *buf)
{
	return statvfs(path, buf);
}

ssize_t
cl_store_test_write(int fd, const void *buf, size_t count)
{
	return write(fd, buf, count);
}
#endif

static int64_t
fake_wall_now(void)
{
	int64_t v;

	(void)pthread_mutex_lock(&g_clock_lock);
	v = g_fake_wall;
	(void)pthread_mutex_unlock(&g_clock_lock);
	return v;
}

static int64_t
fake_mono_now(void)
{
	int64_t v;

	(void)pthread_mutex_lock(&g_clock_lock);
	v = g_fake_mono;
	(void)pthread_mutex_unlock(&g_clock_lock);
	return v;
}

static void
fake_clock_advance(int64_t delta_ms)
{
	(void)pthread_mutex_lock(&g_clock_lock);
	g_fake_mono += delta_ms;
	g_fake_wall += delta_ms / 1000LL;
	(void)pthread_mutex_unlock(&g_clock_lock);
}

static void
hash_fd_cb(
	int descriptor,
	uint64_t size,
	struct ol_cancel *cancel,
	char version[513],
	char sha256[65],
	int *error)
{
	static const char hex[] = "0123456789abcdef";
	struct cl_quickxor qx;
	EVP_MD_CTX *ctx;
	unsigned char dig[32];
	unsigned int dlen;
	uint8_t buf[8192];
	uint64_t off;
	char qbuf[29];
	size_t i;

	(void)cancel;
	*error = 0;
	cl_quickxor_begin(&qx);
	ctx = EVP_MD_CTX_new();
	CHECK(ctx != NULL);
	CHECK(EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1);

	off = 0ULL;
	while (off < size) {
		size_t want;
		ssize_t got;

		want = (size - off > sizeof(buf)) ? sizeof(buf) : (size_t)(size - off);
		got = pread(descriptor, buf, want, (off_t)off);
		if (got <= 0) {
			*error = (got < 0) ? errno : EIO;
			EVP_MD_CTX_free(ctx);
			return;
		}
		cl_quickxor_add(&qx, buf, (size_t)got);
		CHECK(EVP_DigestUpdate(ctx, buf, (size_t)got) == 1);
		off += (uint64_t)got;
	}

	cl_quickxor_end(&qx, qbuf);
	(void)snprintf(version, 513U, "q:%s", qbuf);
	dlen = 0U;
	CHECK(EVP_DigestFinal_ex(ctx, dig, &dlen) == 1);
	EVP_MD_CTX_free(ctx);
	for (i = 0U; i < 32U; i++) {
		sha256[i * 2U] = hex[(dig[i] >> 4) & 0x0fU];
		sha256[i * 2U + 1U] = hex[dig[i] & 0x0fU];
	}
	sha256[64] = '\0';
	if (g_store_sha_versions != 0)
		(void)snprintf(version, 513U, "s:%s", sha256);
}

/*
 * Test harness wrapping one cl_account + ol_db + ol_queue + cl_store.
 */
struct test_env {
	char dir[512];
	char db_path[1024];
	char rescue_dir[1024];
	struct ol_db *db;
	struct cl_account *acct;
	struct ol_queue *queue;
	struct cl_store *store;
	struct cl_model *model;
	char open_objs[16][128];
	size_t open_count;
	unsigned moved_calls;
	char last_moved_from[128];
	char last_moved_to[128];
	pthread_t watch_thr;
	int watch_running;
};

static int
hook_open_cb(void *context, const char *object)
{
	struct test_env *env;
	size_t i;

	env = (struct test_env *)context;
	for (i = 0U; i < env->open_count; i++) {
		if (strcmp(env->open_objs[i], object) == 0)
			return 1;
	}
	return 0;
}

static void
hook_moved_cb(void *context, const char *from, const char *to)
{
	struct test_env *env;
	size_t i;

	env = (struct test_env *)context;
	if (g_moved_extra != NULL)
		g_moved_extra(context, from, to);
	env->moved_calls++;
	(void)snprintf(env->last_moved_from, sizeof(env->last_moved_from), "%s", from);
	(void)snprintf(env->last_moved_to, sizeof(env->last_moved_to), "%s", to);
	for (i = 0U; i < env->open_count; i++) {
		if (strcmp(env->open_objs[i], from) == 0)
			(void)snprintf(env->open_objs[i], sizeof(env->open_objs[i]), "%s", to);
	}
}

static void
store_lock_cb(void *context)
{
	cl_account_lock((struct cl_account *)context);
}

static void
store_unlock_cb(void *context)
{
	cl_account_unlock((struct cl_account *)context);
}

static int
store_last_cb(
	void *context,
	const char *object,
	const struct cl_write *write,
	const char *sha256,
	int *waiting,
	int *there)
{
	struct cl_account *acct;
	size_t at;
	const struct cl_change *ch;
	const struct cl_change *last_ch;

	(void)sha256;
	acct = (struct cl_account *)context;
	*waiting = 0;
	*there = 0;
	at = 0U;
	last_ch = NULL;
	while (cl_order_of(acct->order, object, &at, &ch) == 0) {
		*waiting = 1;
		last_ch = ch;
	}
	if (last_ch != NULL && write->replaces == NULL &&
	    last_ch->edit != NULL && last_ch->edit->op == CL_CONTENT &&
	    last_ch->edit->version != NULL && strcmp(last_ch->edit->version, "") != 0) {
		/* Kept conservative unless store tests exact hash matching. */
		(void)last_ch;
	}
	return 0;
}

static int
store_add_cb(
	void *context,
	const char *object,
	const struct cl_edit *edit,
	const char *base,
	const char *uuid,
	uint64_t size,
	const char *sha256)
{
	struct cl_account *acct;
	struct ol_change ch;
	struct cl_edit ed;
	uint64_t seq;

	acct = (struct cl_account *)context;
	memset(&ch, 0, sizeof(ch));
	(void)snprintf(ch.uuid, sizeof(ch.uuid), "%s", uuid);
	ch.object = (char *)object;
	ch.base = (char *)base;
	ch.payload = (char *)uuid;
	ch.payload_size = size;
	(void)snprintf(ch.payload_hash, sizeof(ch.payload_hash), "%s", sha256);

	ed = *edit;
	seq = 0ULL;
	return cl_engine_add(acct, &ch, &ed, &seq);
}

static void *
watch_thread_fn(void *arg)
{
	struct test_env *env;

	env = (struct test_env *)arg;
	(void)cl_account_watch(env->acct);
	return NULL;
}

static int
restored_noop(void *context, const struct cl_write *write, char fresh[64], char name[256])
{
	(void)context;
	(void)write;
	(void)fresh;
	(void)name;
	return 0;
}

static void
env_open(
	struct test_env *env,
	const char *base,
	const char *sub,
	struct cl_model *model,
	int use_fake_clock,
	int start_watch)
{
	struct cl_account_options aopts;
	struct cl_store_options sopts;
	char sub_dir[1024];
	unsigned damaged;

	memset(env, 0, sizeof(*env));
	env->model = model;
	(void)snprintf(env->dir, sizeof(env->dir), "%s/%s", base, sub);
	(void)mkdir(env->dir, 0700);
	(void)snprintf(sub_dir, sizeof(sub_dir), "%s/incoming", env->dir);
	(void)mkdir(sub_dir, 0700);
	(void)snprintf(sub_dir, sizeof(sub_dir), "%s/payload", env->dir);
	(void)mkdir(sub_dir, 0700);
	(void)snprintf(env->rescue_dir, sizeof(env->rescue_dir), "%s/rescue", env->dir);
	(void)mkdir(env->rescue_dir, 0700);
	(void)snprintf(env->db_path, sizeof(env->db_path), "%s/data.db", env->dir);

	damaged = 0U;
	CHECK(ol_db_open(env->db_path, OL_DB_WRITE, &env->db, &damaged) == 0);

	memset(&aopts, 0, sizeof(aopts));
	aopts.db = env->db;
	aopts.directory = env->dir;
	aopts.remote = &model->vtable;
	aopts.remote_ctx = model;
	aopts.root_id = model->root_id;
	if (use_fake_clock != 0) {
		aopts.now_wall = fake_wall_now;
		aopts.now_mono = fake_mono_now;
	}
	aopts.hooks.open = hook_open_cb;
	aopts.hooks.moved = hook_moved_cb;
	aopts.hooks.context = env;
	CHECK(cl_account_open(&aopts, &env->acct) == 0);

	CHECK(ol_queue_open(env->db, env->dir, damaged, cl_engine_queue_ops(), env->acct, &env->queue) == 0);

	memset(&sopts, 0, sizeof(sopts));
	sopts.db = env->db;
	sopts.directory = env->dir;
	sopts.rescue = env->rescue_dir;
	sopts.boot = "boot1";
	sopts.damaged = damaged;
	sopts.hash = hash_fd_cb;
	sopts.now = use_fake_clock != 0 ? fake_wall_now : NULL;
	sopts.lock = store_lock_cb;
	sopts.unlock = store_unlock_cb;
	sopts.last = store_last_cb;
	sopts.add = store_add_cb;
	sopts.context = env->acct;
	CHECK(cl_store_open(&sopts, &env->store) == 0);
	CHECK(cl_store_recover(env->store, restored_noop, NULL) == 0);

	CHECK(cl_account_attach(env->acct, env->queue, env->store) == 0);
	if (damaged != 0U)
		CHECK(ol_db_damage_done(env->db) == 0);

	if (start_watch != 0) {
		CHECK(pthread_create(&env->watch_thr, NULL, watch_thread_fn, env) == 0);
		env->watch_running = 1;
	}
}

static void
env_close(struct test_env *env)
{
	cl_account_stop(env->acct);
	if (env->watch_running != 0) {
		(void)pthread_join(env->watch_thr, NULL);
		env->watch_running = 0;
	}
	cl_account_close(env->acct);
	cl_store_close(env->store);
	ol_queue_close(env->queue);
	ol_db_close(env->db);
}

static void
env_sync_round(struct test_env *env)
{
	struct ol_outcome out;
	int again;

	do {
		memset(&out, 0, sizeof(out));
		again = 0;
		CHECK(cl_engine_round(env->acct, NULL, &again, &out) == 0);
		CHECK(out.kind == OL_DONE);
		ol_outcome_clear(&out);
	} while (again != 0);
}

static void
env_fast_forward_queue_timers(struct test_env *env)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	struct ol_batch *batch;
	int dirty;

	ol_queue_lock(env->queue);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	dirty = 0;
	has_cursor = 0;
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unread;

		if (ol_db_next(env->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey)) != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;
		memset(&ch, 0, sizeof(ch));
		unread = 0;
		if (ol_queue_db_read_change(env->db, qkey, &ch, &unread) == 0 && unread == 0) {
			if (ch.state == OL_CHANGE_WAITING && ch.next_time > 0) {
				ch.next_time = 0;
				CHECK(ol_queue_db_put_change(batch, &ch) == 0);
				dirty = 1;
			}
		}
		ol_change_clear(&ch);
	}
	if (dirty != 0) {
		CHECK(ol_db_commit(env->db, batch) == 0);
		ol_queue_note_db_commit_locked(env->queue);
	}
	ol_batch_free(batch);
	ol_queue_unlock(env->queue);
}

/*
 * Makes the changes the queue blocked for a while (and retries by itself)
 * due now, as if that while had passed on the queue's own wall clock.
 */
static void
env_retry_blocked(
	struct test_env *env)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	struct ol_batch *batch;
	int dirty;

	ol_queue_lock(env->queue);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	dirty = 0;
	has_cursor = 0;
	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unread;

		if (ol_db_next(env->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey)) != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;
		memset(&ch, 0, sizeof(ch));
		unread = 0;
		if (ol_queue_db_read_change(env->db, qkey, &ch, &unread) == 0 && unread == 0) {
			if (ch.state == OL_CHANGE_BLOCKED && ch.next_time > 0) {
				ch.next_time = 1;
				CHECK(ol_queue_db_put_change(batch, &ch) == 0);
				dirty = 1;
			}
		}
		ol_change_clear(&ch);
	}
	if (dirty != 0) {
		CHECK(ol_db_commit(env->db, batch) == 0);
		ol_queue_note_db_commit_locked(env->queue);
	}
	ol_batch_free(batch);
	ol_queue_unlock(env->queue);
}

static void
env_bypass_debounce_and_send_wall(struct test_env *env, int64_t wall_sec)
{
	int64_t next_time;
	int again;

	(void)pthread_mutex_lock(&g_clock_lock);
	g_fake_mono += 15000LL;
	g_fake_wall += wall_sec;
	(void)pthread_mutex_unlock(&g_clock_lock);
	env_fast_forward_queue_timers(env);
	do {
		/* A change added while sending opens a new coalescing window; pass it too. */
		(void)pthread_mutex_lock(&g_clock_lock);
		g_fake_mono += 15000LL;
		(void)pthread_mutex_unlock(&g_clock_lock);
		next_time = 0;
		again = 0;
		CHECK(cl_engine_sender_step(env->acct, NULL, &next_time, &again) == 0);
	} while (again != 0);
}

/* Lets the queue's wait run out, as if that long had passed on its clock. */
static void
env_queue_wait_passes(struct test_env *env)
{
	ol_queue_lock(env->queue);
	if (env->queue->session_wait_until > 0)
		env->queue->session_wait_until = ol_queue_mono_now() - 1;
	ol_queue_unlock(env->queue);
}

static void
env_bypass_debounce_and_send(struct test_env *env)
{
	env_bypass_debounce_and_send_wall(env, 15LL);
}

static void
write_all_fd(int fd, const void *bytes, size_t len)
{
	size_t off;

	off = 0U;
	while (off < len) {
		ssize_t w;

		w = write(fd, (const uint8_t *)bytes + off, len - off);
		CHECK(w > 0);
		off += (size_t)w;
	}
}

static void
env_create_and_finish(
	struct test_env *env,
	const char *obj,
	const char *parent,
	const char *name,
	const void *bytes,
	size_t len,
	int64_t modified)
{
	int fd;
	struct cl_write w;
	struct cl_store_result res;

	CHECK(cl_store_create(env->store, obj, parent, name, &fd, &w) == 0);
	if (len > 0U)
		write_all_fd(fd, bytes, len);
	(void)close(fd);
	if (modified >= 0) {
		w.modified = modified;
		CHECK(cl_store_write_changed(env->store, &w) == 0);
	}
	CHECK(cl_store_finish(env->store, w.file, 0, NULL, &res) == 0);
	cl_write_clear(&w);
}

static void
env_modify_and_finish(
	struct test_env *env,
	const char *obj,
	const char *base,
	const char *base_sha256,
	const char *parent,
	const char *name,
	const void *bytes,
	size_t len,
	int64_t modified)
{
	struct cl_write as;
	struct cl_write w;
	struct cl_copy copy;
	uint64_t file_num;
	int fd;
	int shared;
	struct cl_store_result res;

	file_num = 0ULL;
	memset(&copy, 0, sizeof(copy));
	if (cl_store_copy(env->store, obj, &copy) == 0) {
		fd = -1;
		shared = 0;
		if (cl_store_open_copy(env->store, obj, &copy, &fd, &shared) == 0) {
			(void)close(fd);
			if (shared == 0)
				file_num = copy.file;
		}
		cl_copy_clear(&copy);
	}
	if (file_num == 0ULL) {
		struct cl_ranges r;

		fd = -1;
		CHECK(cl_store_new_copy(env->store, obj, base != NULL ? base : "", 0ULL, &fd, &copy) == 0);
		(void)close(fd);
		memset(&r, 0, sizeof(r));
		CHECK(cl_store_filled(env->store, obj, copy.file, &r,
				      base_sha256 != NULL ? base_sha256 : "0000000000000000000000000000000000000000000000000000000000000000") == 0);
		cl_ranges_clear(&r);
		file_num = copy.file;
		cl_copy_clear(&copy);
	}

	memset(&as, 0, sizeof(as));
	as.file = file_num;
	as.object = (char *)obj;
	as.base = (char *)base;
	if (base_sha256 != NULL)
		(void)snprintf(as.base_sha256, sizeof(as.base_sha256), "%s", base_sha256);
	as.parent = (char *)parent;
	as.name = (char *)name;
	as.modified = modified;

	CHECK(cl_store_modify(env->store, &as, &w) == 0);
	fd = -1;
	shared = 0;
	CHECK(cl_store_open_write(env->store, w.file, &fd, &shared) == 0);
	CHECK(ftruncate(fd, 0) == 0);
	if (len > 0U)
		write_all_fd(fd, bytes, len);
	(void)close(fd);
	if (modified >= 0) {
		w.modified = modified;
		CHECK(cl_store_write_changed(env->store, &w) == 0);
	}
	CHECK(cl_store_finish(env->store, w.file, 0, NULL, &res) == 0);
	cl_write_clear(&w);
}

static void
env_add_simple(
	struct test_env *env,
	const char *obj,
	unsigned op,
	int folder,
	const char *parent,
	const char *name,
	const char *base,
	const char *version,
	const char *replaces,
	const char *replaces_ver,
	int tree_flag,
	uint64_t *seq_out)
{
	struct ol_change ch;
	struct cl_edit ed;

	memset(&ch, 0, sizeof(ch));
	ch.object = (char *)obj;
	ch.base = (char *)base;
	memset(&ed, 0, sizeof(ed));
	ed.op = op;
	ed.folder = folder;
	ed.parent = (char *)parent;
	ed.name = (char *)name;
	ed.version = (char *)version;
	ed.replaces = (char *)replaces;
	ed.replaces_version = (char *)replaces_ver;
	ed.modified = -1;
	ed.tree = tree_flag;

	cl_account_lock(env->acct);
	CHECK(cl_engine_add(env->acct, &ch, &ed, seq_out) == 0);
	cl_account_unlock(env->acct);
}

static void
check_blocked_word(struct test_env *env, uint64_t seq, const char *word)
{
	struct ol_change ch;
	int found;
	uint64_t after;

	found = 0;
	after = 0ULL;
	for (;;) {
		memset(&ch, 0, sizeof(ch));
		if (ol_queue_next(env->queue, NULL, after, &ch) == ENOENT)
			break;
		after = ch.seq;
		if (ch.seq == seq) {
			CHECK(ch.state == OL_CHANGE_BLOCKED);
			CHECK(strcmp(ch.error, word) == 0);
			found = 1;
			ol_change_clear(&ch);
			break;
		}
		ol_change_clear(&ch);
	}
	CHECK(found != 0);
}

/* The version a quickXorHash service gives bytes. */
static void
quickxor_version(
	const void *bytes,
	size_t len,
	char out[64])
{
	struct cl_quickxor hash;
	char text[29];

	cl_quickxor_begin(&hash);
	cl_quickxor_add(&hash, bytes, len);
	cl_quickxor_end(&hash, text);
	(void)snprintf(out, 64U, "q:%s", text);
}

/* Counts the live items of the model whose name marks a conflict copy. */
static size_t
model_conflict_copies(
	struct cl_model *m)
{
	struct cl_model_item got;
	char id[128];
	size_t i;
	size_t count;

	count = 0U;
	for (i = 0U; i < m->item_count; i++) {
		if (m->items[i].used == 0 || strstr(m->items[i].name, " (Conflict ") == NULL)
			continue;
		(void)snprintf(id, sizeof(id), "%s", m->items[i].id);
		if (cl_model_get_item(m, id, &got) != 0)
			continue;
		free(got.bytes);
		if (got.trashed == 0)
			count++;
	}
	return count;
}

/* Checks that exactly one live file (parent, name) holds bytes. */
static void
check_model_file(
	struct cl_model *m,
	const char *parent,
	const char *name,
	const char *bytes)
{
	struct cl_model_item got;

	CHECK(cl_model_count_live(m, parent, name) == 1U);
	CHECK(cl_model_find_live(m, parent, name, &got) == 0);
	CHECK(got.len == strlen(bytes));
	CHECK(memcmp(got.bytes, bytes, got.len) == 0);
	free(got.bytes);
}

/*
 * Test 1: Full op x state matrix (conflicts -> BLOCK) and sent_twice_is_one.
 */
static void
test_group1_ops_and_sent_twice(const char *base)
{
	struct cl_model model;
	struct test_env env;
	char fid[128];
	char did[128];
	struct cl_model_item mi;
	struct cl_model_fault flt;
	uint64_t seq;
	size_t waiting;
	size_t blocked;

	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	env_open(&env, base, "g1", &model, 1, 0);
	env_sync_round(&env);

	/* Refuses invalid OneDrive name without hitting remote. */
	env_add_simple(&env, "new-badname", CL_MAKE, 1, "R1", "bad:name", "", NULL, NULL, NULL, 0, &seq);
	env_bypass_debounce_and_send(&env);
	check_blocked_word(&env, seq, "name");
	CHECK(ol_queue_discard(env.queue, seq) == 0);

	/* Missing new- parent with no queued MAKE -> REFUSED("gone"). */
	env_add_simple(&env, "new-orphan", CL_MAKE, 1, "new-missing-parent", "ok", "", NULL, NULL, NULL, 0, &seq);
	env_bypass_debounce_and_send(&env);
	check_blocked_word(&env, seq, "gone");
	CHECK(ol_queue_discard(env.queue, seq) == 0);

	/* MAKE collision on remote -> auto-resolved with conflict sibling name. */
	CHECK(cl_model_put_file(&model, "R1", "collide.txt", "remote", 6U, 100, fid) == 0);
	env_sync_round(&env);
	env_create_and_finish(&env, "new-col1", "R1", "collide.txt", "local!", 6U, 200);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &waiting, &blocked);
	CHECK(waiting == 0U && blocked == 0U);
	CHECK(cl_model_find_live(&model, "R1", "collide.txt", &mi) == 0);
	CHECK(mi.len == 6U && memcmp(mi.bytes, "remote", 6U) == 0);
	free(mi.bytes);
	{
		char cname[256];

		cl_engine_conflict_name(env.acct, "collide.txt", 0, 1U, cname);
		CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
		CHECK(mi.len == 6U && memcmp(mi.bytes, "local!", 6U) == 0);
		free(mi.bytes);
	}

	/* CONTENT conflict when remote changed -> forked with conflict sibling name. */
	CHECK(cl_model_put_file(&model, "R1", "editme.txt", "v1", 2U, 100, fid) == 0);
	env_sync_round(&env);
	CHECK(cl_model_get_item(&model, fid, &mi) == 0);
	CHECK(cl_model_update_file(&model, fid, "v2-remote", 9U, 110) == 0);
	env_modify_and_finish(&env, fid, mi.version, NULL, "R1", "editme.txt", "v2-local", 8U, 120);
	free(mi.bytes);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &waiting, &blocked);
	CHECK(waiting == 0U && blocked == 0U);
	CHECK(cl_model_find_live(&model, "R1", "editme.txt", &mi) == 0);
	CHECK(mi.len == 9U && memcmp(mi.bytes, "v2-remote", 9U) == 0);
	free(mi.bytes);
	{
		char cname[256];

		cl_engine_conflict_name(env.acct, "editme.txt", 0, 1U, cname);
		CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
		CHECK(mi.len == 8U && memcmp(mi.bytes, "v2-local", 8U) == 0);
		free(mi.bytes);
	}

	/* Non-empty folder REMOVE -> resolved DONE with current item restored. */
	CHECK(cl_model_mkdir(&model, "R1", "nonempty", did) == 0);
	CHECK(cl_model_put_file(&model, did, "inside.txt", "x", 1U, 100, fid) == 0);
	env_sync_round(&env);
	env_add_simple(&env, did, CL_REMOVE, 1, NULL, NULL, "", NULL, NULL, NULL, 0, &seq);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &waiting, &blocked);
	CHECK(waiting == 0U && blocked == 0U);
	CHECK(cl_model_count_live(&model, "R1", "nonempty") == 1U);
	{
		struct cl_seen seen;

		cl_account_lock(env.acct);
		CHECK(cl_tree_get(env.acct->tree, did, &seen) == 0);
		CHECK(cl_tree_get(env.acct->tree, fid, &seen) == 0);
		cl_account_unlock(env.acct);
	}

	/* sent_twice_is_one: cut_after on MAKE folder, MAKE file, CONTENT, MOVE, REMOVE. */
	memset(&flt, 0, sizeof(flt));
	flt.op_filter = 1;
	flt.kind = CL_MODEL_FAULT_CUT_AFTER;
	cl_model_add_fault(&model, &flt);
	env_add_simple(&env, "new-dir-twice", CL_MAKE, 1, "R1", "dir_once", "", NULL, NULL, NULL, 0, &seq);
	env_bypass_debounce_and_send(&env);
	fake_clock_advance(10000LL);
	env_bypass_debounce_and_send(&env);
	CHECK(cl_model_count_live(&model, "R1", "dir_once") == 1U);

	cl_model_add_fault(&model, &flt);
	env_create_and_finish(&env, "new-file-twice", "R1", "file_once.txt", "hello-once", 10U, 200);
	env_bypass_debounce_and_send(&env);
	fake_clock_advance(10000LL);
	env_bypass_debounce_and_send(&env);
	CHECK(cl_model_count_live(&model, "R1", "file_once.txt") == 1U);
	CHECK(cl_model_find_live(&model, "R1", "file_once.txt", &mi) == 0);
	CHECK(mi.len == 10U && memcmp(mi.bytes, "hello-once", 10U) == 0);

	/* CONTENT cut_after. */
	memset(&flt, 0, sizeof(flt));
	flt.op_filter = 2;
	flt.kind = CL_MODEL_FAULT_CUT_AFTER;
	cl_model_add_fault(&model, &flt);
	env_modify_and_finish(&env, mi.id, mi.version, NULL, "R1", "file_once.txt", "hello-two!", 10U, 205);
	free(mi.bytes);
	env_bypass_debounce_and_send(&env);
	fake_clock_advance(10000LL);
	env_bypass_debounce_and_send(&env);
	CHECK(cl_model_find_live(&model, "R1", "file_once.txt", &mi) == 0);
	CHECK(mi.len == 10U && memcmp(mi.bytes, "hello-two!", 10U) == 0);

	/* MOVE cut_after. */
	memset(&flt, 0, sizeof(flt));
	flt.op_filter = 3;
	flt.kind = CL_MODEL_FAULT_CUT_AFTER;
	cl_model_add_fault(&model, &flt);
	env_add_simple(&env, mi.id, CL_MOVE, 0, "R1", "file_moved.txt", mi.version, NULL, NULL, NULL, 0, &seq);
	env_bypass_debounce_and_send(&env);
	fake_clock_advance(10000LL);
	env_bypass_debounce_and_send(&env);
	CHECK(cl_model_count_live(&model, "R1", "file_once.txt") == 0U);
	CHECK(cl_model_count_live(&model, "R1", "file_moved.txt") == 1U);

	/* REMOVE cut_after. */
	memset(&flt, 0, sizeof(flt));
	flt.op_filter = 4;
	flt.kind = CL_MODEL_FAULT_CUT_AFTER;
	cl_model_add_fault(&model, &flt);
	env_add_simple(&env, mi.id, CL_REMOVE, 0, NULL, NULL, mi.version, NULL, NULL, NULL, 0, &seq);
	free(mi.bytes);
	env_bypass_debounce_and_send(&env);
	fake_clock_advance(10000LL);
	env_bypass_debounce_and_send(&env);
	CHECK(cl_model_count_live(&model, "R1", "file_moved.txt") == 0U);

	ol_queue_counts(env.queue, &waiting, &blocked);
	CHECK(waiting == 0U && blocked == 0U);

	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * Test 2: same_mark_other_bytes (QuickXorHash twin pairs).
 */
static void
test_group2_same_mark_other_bytes(const char *base)
{
	struct cl_model model;
	struct test_env m1;
	struct test_env m2;
	uint8_t twin_a[320];
	uint8_t twin_b[320];
	struct cl_quickxor qx;
	char qa[29];
	char qb[29];
	struct cl_model_item mi;
	int fd;
	struct cl_copy copy;
	struct cl_ranges r;
	struct cl_model_fault flt;
	size_t i;

	for (i = 0U; i < sizeof(twin_a); i++) {
		twin_a[i] = (uint8_t)('A' + (i % 26U));
		twin_b[i] = twin_a[i];
	}
	twin_b[0] ^= 0x01U;
	twin_b[160] ^= 0x01U;

	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, twin_a, sizeof(twin_a));
	cl_quickxor_end(&qx, qa);
	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, twin_b, sizeof(twin_b));
	cl_quickxor_end(&qx, qb);
	CHECK(strcmp(qa, qb) == 0);

	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	env_open(&m1, base, "g2_m1", &model, 1, 0);
	env_open(&m2, base, "g2_m2", &model, 1, 0);
	env_sync_round(&m1);
	env_sync_round(&m2);

	/* (a) Machine 1 uploads twin_a, then saves twin_b with identical QuickXorHash. */
	env_create_and_finish(&m1, "new-twin", "R1", "twin.bin", twin_a, sizeof(twin_a), 500);
	env_bypass_debounce_and_send(&m1);
	CHECK(cl_model_find_live(&model, "R1", "twin.bin", &mi) == 0);
	CHECK(memcmp(mi.bytes, twin_a, sizeof(twin_a)) == 0);

	/* Machine 2 caches twin_a locally. */
	env_sync_round(&m2);
	fd = -1;
	memset(&copy, 0, sizeof(copy));
	CHECK(cl_store_new_copy(m2.store, mi.id, mi.version, sizeof(twin_a), &fd, &copy) == 0);
	write_all_fd(fd, twin_a, sizeof(twin_a));
	(void)close(fd);
	memset(&r, 0, sizeof(r));
	r.whole = 1U;
	CHECK(cl_store_filled(m2.store, mi.id, copy.file, &r,
			      "0000000000000000000000000000000000000000000000000000000000000000") == 0);
	cl_ranges_clear(&r);
	cl_copy_clear(&copy);

	/* (c) Machine 1 uploads twin_b (same version q:..., same size) with cut_after! */
	memset(&flt, 0, sizeof(flt));
	flt.op_filter = 2;
	flt.kind = CL_MODEL_FAULT_CUT_AFTER;
	cl_model_add_fault(&model, &flt);
	env_modify_and_finish(&m1, mi.id, mi.version, "1111111111111111111111111111111111111111111111111111111111111111",
			      "R1", "twin.bin", twin_b, sizeof(twin_b), 510);
	free(mi.bytes);
	env_bypass_debounce_and_send(&m1);
	fake_clock_advance(10000LL);
	env_bypass_debounce_and_send(&m1);

	CHECK(cl_model_find_live(&model, "R1", "twin.bin", &mi) == 0);
	CHECK(memcmp(mi.bytes, twin_b, sizeof(twin_b)) == 0);

	/* (b) Machine 2 syncs; engine_took sees same version + different mtime -> forgets k/c! */
	env_sync_round(&m2);
	CHECK(cl_store_copy(m2.store, mi.id, &copy) == ENOENT);
	free(mi.bytes);

	env_close(&m1);
	env_close(&m2);
	cl_model_destroy(&model);
}

/*
 * Test 3: service_rewrites_the_bytes (3 consecutive saves + rounds -> 0 conflicts).
 */
static void
test_group3_service_rewrites_bytes(const char *base)
{
	struct cl_model model;
	struct test_env env;
	struct cl_model_item mi;
	size_t waiting;
	size_t blocked;

	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.rewrite_bytes = 1;
	model.now_wall = fake_wall_now;
	env_open(&env, base, "g3", &model, 1, 0);
	env_sync_round(&env);

	env_create_and_finish(&env, "new-doc", "R1", "doc.docx", "draft-1", 7U, 100);
	env_bypass_debounce_and_send(&env);
	env_sync_round(&env);
	CHECK(cl_model_find_live(&model, "R1", "doc.docx", &mi) == 0);

	/* Clean 3-round save cycle using the actual item version/ours. */
	{
		char id_buf[128];
		void *raw;
		size_t rlen;
		int gone;
		struct cl_item ci;
		char ikey[OL_DB_KEY_MAX + 1U];
		int round;

		(void)snprintf(id_buf, sizeof(id_buf), "%s", mi.id);
		free(mi.bytes);
		CHECK(ol_key(ikey, sizeof(ikey), "drive", id_buf) == 0);

		for (round = 0; round < 3; round++) {
			char payload[32];

			raw = NULL;
			rlen = 0U;
			gone = 0;
			CHECK(ol_item_get(env.db, ikey, &raw, &rlen, &gone) == 0);
			memset(&ci, 0, sizeof(ci));
			CHECK(cl_item_read(raw, rlen, &ci) == 0);
			free(raw);

			(void)snprintf(payload, sizeof(payload), "rev-%d", round + 2);
			env_modify_and_finish(&env, id_buf, ci.version, NULL, "R1", "doc.docx",
					      payload, strlen(payload), 120 + round * 10);
			cl_item_clear(&ci);
			env_bypass_debounce_and_send(&env);
			env_sync_round(&env);

			ol_queue_counts(env.queue, &waiting, &blocked);
			CHECK(waiting == 0U && blocked == 0U);
		}
	}

	CHECK(cl_model_find_live(&model, "R1", "doc.docx", &mi) == 0);
	CHECK(mi.len == 10U && memcmp(mi.bytes, "rev-4 [rw]", 10U) == 0);
	free(mi.bytes);

	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * Test 4: became_while_open, everything_again, and made_removed_made_again.
 */
static void
test_group4_became_rebuild_remove(const char *base)
{
	struct cl_model model;
	struct test_env env;
	struct cl_write w;
	struct cl_store_result res;
	struct cl_model_item mi;
	int fd;
	int shared;
	int i;

	/* 4a: became_while_open across pre-reply, post-a/, and post-moved. */
	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	env_open(&env, base, "g4a", &model, 1, 0);
	env_sync_round(&env);

	env_create_and_finish(&env, "new-bw1", "R1", "bw1.txt", "first", 5U, 100);
	/* Opens a second write on new-bw1 BEFORE MAKE finishes! */
	{
		struct cl_copy cpy;
		struct cl_ranges r;
		struct cl_write as;
		int cfd;

		cfd = -1;
		memset(&cpy, 0, sizeof(cpy));
		CHECK(cl_store_new_copy(env.store, "new-bw1", "", 5ULL, &cfd, &cpy) == 0);
		write_all_fd(cfd, "first", 5U);
		(void)close(cfd);
		memset(&r, 0, sizeof(r));
		r.whole = 1U;
		CHECK(cl_store_filled(env.store, "new-bw1", cpy.file, &r,
				      "0000000000000000000000000000000000000000000000000000000000000000") == 0);
		cl_ranges_clear(&r);

		memset(&as, 0, sizeof(as));
		as.file = cpy.file;
		as.object = "new-bw1";
		as.parent = "R1";
		as.name = "bw1.txt";
		as.modified = 110;
		CHECK(cl_store_modify(env.store, &as, &w) == 0);
		cl_copy_clear(&cpy);
	}
	(void)snprintf(env.open_objs[env.open_count++], 128U, "new-bw1");

	/* MAKE finishes -> a/new-bw1 committed -> cl_account_lock runs cl_account_became! */
	env_bypass_debounce_and_send(&env);
	cl_account_lock(env.acct);
	cl_account_unlock(env.acct);
	CHECK(env.moved_calls >= 1U);

	/* Now finishes the open write (k/w's object was already migrated by cl_store_became!). */
	fd = -1;
	shared = 0;
	CHECK(cl_store_open_write(env.store, w.file, &fd, &shared) == 0);
	CHECK(ftruncate(fd, 0) == 0);
	write_all_fd(fd, "second", 6U);
	(void)close(fd);
	CHECK(cl_store_finish(env.store, w.file, 0, NULL, &res) == 0);
	cl_write_clear(&w);
	env_bypass_debounce_and_send(&env);

	CHECK(cl_model_find_live(&model, "R1", "bw1.txt", &mi) == 0);
	CHECK(mi.len == 6U && memcmp(mi.bytes, "second", 6U) == 0);
	free(mi.bytes);
	env_close(&env);
	cl_model_destroy(&model);

	/* 4b: everything_again + folder with 20 children. */
	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	env_open(&env, base, "g4b", &model, 1, 0);
	env_sync_round(&env);

	{
		uint64_t fseq;
		struct cl_seen before_seen;
		struct cl_seen after_seen;
		size_t cnt_before;
		size_t cnt_after;

		env_add_simple(&env, "new-fld", CL_MAKE, 1, "R1", "bulk", "", NULL, NULL, NULL, 0, &fseq);
		for (i = 0; i < 20; i++) {
			char obj[32];
			char nm[32];

			(void)snprintf(obj, sizeof(obj), "new-c%d", i);
			(void)snprintf(nm, sizeof(nm), "c%02d.txt", i);
			env_create_and_finish(&env, obj, "new-fld", nm, "kid", 3U, 200);
		}

		/* Forces a watch overflow -> changes.all = 1 -> full rebuild! */
		cl_account_lock(env.acct);
		CHECK(cl_tree_get(env.acct->tree, "new-c0", &before_seen) == 0);
		cnt_before = cl_tree_count(env.acct->tree);
		env.acct->rebuild_needed = 1;
		cl_account_unlock(env.acct);

		cl_account_lock(env.acct);
		CHECK(cl_tree_get(env.acct->tree, "new-c0", &after_seen) == 0);
		cnt_after = cl_tree_count(env.acct->tree);
		cl_account_unlock(env.acct);
		CHECK(cnt_before == cnt_after);
		CHECK(before_seen.node == after_seen.node);

		/* Lets everything settle and checks all 20 children live under the new folder id. */
		env_bypass_debounce_and_send(&env);
		CHECK(cl_model_find_live(&model, "R1", "bulk", &mi) == 0);
		for (i = 0; i < 20; i++) {
			char nm[32];

			(void)snprintf(nm, sizeof(nm), "c%02d.txt", i);
			CHECK(cl_model_count_live(&model, mi.id, nm) == 1U);
		}
		free(mi.bytes);
	}
	env_close(&env);
	cl_model_destroy(&model);

	/* 4c: made_removed_made_again (with locked REMOVE -> retry -> 0 conflicts). */
	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	env_open(&env, base, "g4c", &model, 1, 0);
	env_sync_round(&env);

	{
		struct cl_model_fault flt;
		uint64_t rem_seq;
		size_t waiting;
		size_t blocked;

		/* MAKE cut_after -> F1 exists on service, new-m1 is unsure. */
		memset(&flt, 0, sizeof(flt));
		flt.op_filter = 1;
		flt.kind = CL_MODEL_FAULT_CUT_AFTER;
		cl_model_add_fault(&model, &flt);
		env_create_and_finish(&env, "new-m1", "R1", "reborn.txt", "first-body", 10U, 100);
		env_bypass_debounce_and_send(&env);

		/* Queues REMOVE on new-m1 (blocked "locked"), then recreates same name new-m2! */
		memset(&flt, 0, sizeof(flt));
		flt.op_filter = 4;
		flt.kind = CL_MODEL_FAULT_OUTCOME;
		flt.outcome_kind = OL_REFUSED;
		(void)snprintf(flt.word, sizeof(flt.word), "locked");
		cl_model_add_fault(&model, &flt);

		{
			struct cl_seen seen;
			char rm_base[513];

			rm_base[0] = '\0';
			cl_account_lock(env.acct);
			if (cl_tree_get(env.acct->tree, "new-m1", &seen) == 0 && seen.version != NULL)
				(void)snprintf(rm_base, sizeof(rm_base), "%s", seen.version);
			cl_account_unlock(env.acct);
			env_add_simple(&env, "new-m1", CL_REMOVE, 0, NULL, NULL, rm_base, NULL, NULL, NULL, 0, &rem_seq);
		}
		env_create_and_finish(&env, "new-m2", "R1", "reborn.txt", "second-body", 11U, 150);
		env_bypass_debounce_and_send(&env);
		check_blocked_word(&env, rem_seq, "locked");

		/* Retries REMOVE: new-m1 settles F1 + bins F1, then new-m2 creates F2 at reborn.txt! */
		CHECK(ol_queue_retry(env.queue, rem_seq, 0) == 0);
		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &waiting, &blocked);
		CHECK(waiting == 0U && blocked == 0U);
		CHECK(cl_model_count_live(&model, "R1", "reborn.txt") == 1U);
		CHECK(cl_model_find_live(&model, "R1", "reborn.txt", &mi) == 0);
		CHECK(mi.len == 11U && memcmp(mi.bytes, "second-body", 11U) == 0);
		free(mi.bytes);
	}
	env_close(&env);
	cl_model_destroy(&model);
}

struct side_ctx {
	struct test_env *env;
	struct cl_line line;
};

static void *
side_sender_fn(void *arg)
{
	struct side_ctx *ctx;

	ctx = (struct side_ctx *)arg;
	(void)cl_engine_sender_loop(ctx->env->acct, &ctx->line);
	return NULL;
}

/*
 * Test 5: offline_then_restart and children_go_side_by_side (concurrency == 2).
 */
static void
test_group5_offline_and_parallel(const char *base)
{
	struct cl_model model;
	struct test_env env;
	struct cl_model_fault flt;
	uint64_t fseq;
	int i;

	/* 5a: offline_then_restart. */
	cl_model_init(&model, 's', 0, 1, CL_NAMES_ANY);
	model.now_wall = fake_wall_now;
	env_open(&env, base, "g5a", &model, 1, 0);
	env_sync_round(&env);

	memset(&flt, 0, sizeof(flt));
	flt.op_filter = 1;
	flt.kind = CL_MODEL_FAULT_OUTCOME;
	flt.outcome_kind = OL_OFFLINE;
	flt.sticky = 1;
	cl_model_add_fault(&model, &flt);

	env_create_and_finish(&env, "new-off", "R1", "offline.txt", "offline-data", 12U, 300);
	env_bypass_debounce_and_send(&env);
	CHECK(cl_model_count_live(&model, "R1", "offline.txt") == 0U);
	env_close(&env);

	cl_model_clear_faults(&model);
	env_open(&env, base, "g5a", &model, 1, 0);
	env_bypass_debounce_and_send(&env);
	CHECK(cl_model_count_live(&model, "R1", "offline.txt") == 1U);
	env_close(&env);
	cl_model_destroy(&model);

	/* 5b: children_go_side_by_side (1 folder + 50 files, 2 sender threads). */
	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.io_delay_ms = 5;
	env_open(&env, base, "g5b", &model, 0, 1);
	env_sync_round(&env);

	env_add_simple(&env, "new-pdir", CL_MAKE, 1, "R1", "par_dir", "", NULL, NULL, NULL, 0, &fseq);
	for (i = 0; i < 50; i++) {
		char obj[32];
		char nm[32];

		(void)snprintf(obj, sizeof(obj), "new-p%d", i);
		(void)snprintf(nm, sizeof(nm), "p%02d.txt", i);
		env_create_and_finish(&env, obj, "new-pdir", nm, "parallel", 8U, -1);
	}

	{
		pthread_t t1;
		pthread_t t2;
		struct side_ctx c1;
		struct side_ctx c2;
		size_t w;
		size_t b;
		int tries;

		memset(&c1, 0, sizeof(c1));
		memset(&c2, 0, sizeof(c2));
		c1.env = &env;
		c2.env = &env;
		CHECK(pthread_create(&t1, NULL, side_sender_fn, &c1) == 0);
		CHECK(pthread_create(&t2, NULL, side_sender_fn, &c2) == 0);

		for (tries = 0; tries < 200; tries++) {
			ol_queue_counts(env.queue, &w, &b);
			if (w == 0U && b == 0U)
				break;
			(void)usleep(50000U);
		}
		cl_account_stop(env.acct);
		(void)pthread_join(t1, NULL);
		(void)pthread_join(t2, NULL);

		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		CHECK(model.max_concurrent_calls == 2);
	}

	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * Test 6: one_stuck_others_go (repeated cut at same byte moves to blocked).
 */
static void
test_group6_one_stuck_others_go(const char *base)
{
	struct cl_model model;
	struct test_env env;
	struct cl_model_fault flt;
	uint8_t big_buf[4096];
	int i;
	size_t w;
	size_t b;
	struct ol_change ch;

	memset(big_buf, 'Z', sizeof(big_buf));
	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	model.advance_clock = fake_clock_advance;
	env_open(&env, base, "g6", &model, 1, 0);
	env_sync_round(&env);

	/* Stuck file repeatedly cuts at 1024 bytes, advancing 60s each time. */
	memset(&flt, 0, sizeof(flt));
	flt.op_filter = 1;
	(void)snprintf(flt.target_name, sizeof(flt.target_name), "stuck.bin");
	flt.kind = CL_MODEL_FAULT_CUT_MID;
	flt.cut_mid_bytes = 1024ULL;
	flt.sticky = 1;
	flt.advance_mono_ms = 60000LL;
	cl_model_add_fault(&model, &flt);

	env_create_and_finish(&env, "new-stuck", "R1", "stuck.bin", big_buf, sizeof(big_buf), 100);
	for (i = 0; i < 20; i++) {
		char obj[32];
		char nm[32];

		(void)snprintf(obj, sizeof(obj), "new-ok%d", i);
		(void)snprintf(nm, sizeof(nm), "ok%02d.txt", i);
		env_create_and_finish(&env, obj, "R1", nm, "good", 4U, 100);
	}

	for (i = 0; i < 12; i++) {
		fake_clock_advance(600000LL);
		env_bypass_debounce_and_send(&env);
	}

	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 0U && b == 1U);
	CHECK(ol_queue_next(env.queue, NULL, 0ULL, &ch) == 0);
	CHECK(ch.state == OL_CHANGE_BLOCKED);
	CHECK(strcmp(ch.error, "stalled") == 0 || strcmp(ch.error, "failing") == 0);
	ol_change_clear(&ch);

	for (i = 0; i < 20; i++) {
		char nm[32];

		(void)snprintf(nm, sizeof(nm), "ok%02d.txt", i);
		CHECK(cl_model_count_live(&model, "R1", nm) == 1U);
	}

	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * Test 7: classifications (WAIT, FULL, SIGN_IN), 10s debounce cap, and TSan.
 */
static void
test_group7_classifications_and_debounce(const char *base)
{
	struct cl_model model;
	struct test_env env;
	struct cl_model_fault flt;
	size_t w;
	size_t b;
	uint64_t seq;
	int i;

	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	env_open(&env, base, "g7", &model, 1, 0);
	env_sync_round(&env);

	/* WAIT, SIGN_IN, FULL classifications. */
	memset(&flt, 0, sizeof(flt));
	flt.op_filter = 1;
	flt.kind = CL_MODEL_FAULT_OUTCOME;
	flt.outcome_kind = OL_WAIT;
	cl_model_add_fault(&model, &flt);
	env_create_and_finish(&env, "new-w", "R1", "w.txt", "wait", 4U, 100);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 1U && b == 0U);

	ol_queue_wake(env.queue);
	flt.outcome_kind = OL_SIGN_IN;
	cl_model_add_fault(&model, &flt);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 1U && b == 0U);

	ol_queue_wake(env.queue);
	flt.outcome_kind = OL_FULL;
	cl_model_add_fault(&model, &flt);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 1U && b == 0U);

	/* Clears FULL pause via wake and lets it succeed. */
	ol_queue_wake(env.queue);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 0U && b == 0U);
	CHECK(cl_model_count_live(&model, "R1", "w.txt") == 1U);

	/* A wait that names no time passes by itself; no wake is needed. */
	flt.outcome_kind = OL_WAIT;
	cl_model_add_fault(&model, &flt);
	env_create_and_finish(&env, "new-w2", "R1", "w2.txt", "again", 5U, 101);
	env_bypass_debounce_and_send(&env);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 1U && b == 0U);
	env_queue_wait_passes(&env);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 0U && b == 0U);
	CHECK(cl_model_count_live(&model, "R1", "w2.txt") == 1U);

	/* 10s debounce cap: keep adding every 500ms -> at 10s wait_sender returns! */
	for (i = 0; i < 20; i++) {
		char obj[32];
		char nm[32];

		(void)snprintf(obj, sizeof(obj), "new-deb%d", i);
		(void)snprintf(nm, sizeof(nm), "deb%02d", i);
		env_add_simple(&env, obj, CL_MAKE, 1, "R1", nm, "", NULL, NULL, NULL, 0, &seq);
		if (i < 19)
			fake_clock_advance(500LL);
	}
	/* After 19 * 500ms = 9.5s, debounce is still active; +500ms reaches 10s cap! */
	fake_clock_advance(500LL);
	CHECK(cl_account_wait_sender(env.acct, 0LL, 0LL) == 0);
	CHECK(env.acct->debounce_active == 0);
	{
		int64_t nt;
		int ag;

		do {
			nt = 0;
			ag = 0;
			CHECK(cl_engine_sender_step(env.acct, NULL, &nt, &ag) == 0);
		} while (ag != 0);
	}
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 0U && b == 0U);

	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * Test 8: Every row of the conflict table x unsure 0/1, conflict name
 * overlapping (4x in same minute + already ending in conflict tag), and
 * cl_account_became dual-k/w splitting.
 */
static void
test_group8_conflict_table(const char *base)
{
	int unsure_mode;
	int i;

	for (unsure_mode = 0; unsure_mode <= 1; unsure_mode++) {
		struct cl_model model;
		struct test_env env;
		char sub[32];
		char fid[128];
		char did[128];
		char fid2[128];
		struct cl_model_item mi;
		struct cl_model_fault flt;
		uint64_t seq;
		size_t w;
		size_t b;
		char cname[256];

		(void)snprintf(sub, sizeof(sub), "g8_u%d", unsure_mode);
		cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
		model.now_wall = fake_wall_now;
		env_open(&env, base, sub, &model, 1, 0);
		env_sync_round(&env);

		/* 1. MAKE file | same name file already_there -> DONE (becomes that id). */
		CHECK(cl_model_put_file(&model, "R1", "mk_same.txt", "same-body", 9U, 500, fid) == 0);
		env_sync_round(&env);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 1;
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &flt);
		}
		env_create_and_finish(&env, "new-mk-same", "R1", "mk_same.txt", "same-body", 9U,
				      unsure_mode != 0 ? 505 : 500);
		env_bypass_debounce_and_send(&env);
		if (unsure_mode != 0) {
			fake_clock_advance(10000LL);
			env_bypass_debounce_and_send(&env);
		}
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		CHECK(cl_model_count_live(&model, "R1", "mk_same.txt") == 1U);
		{
			char resolved[1025];
			void *aval;
			size_t alen;

			aval = NULL;
			alen = 0U;
			CHECK(ol_db_get(env.db, "a/new-mk-same", &aval, &alen) == 0);
			CHECK(alen < sizeof(resolved));
			memcpy(resolved, aval, alen);
			resolved[alen] = '\0';
			free(aval);
			CHECK(strcmp(resolved, "i/drive/") != 0);
		}

		/* 2. MAKE file | same name file (different) -> conflict name + AGAIN. */
		CHECK(cl_model_put_file(&model, "R1", "mk_diff.txt", "remote-diff", 11U, 500, fid) == 0);
		env_sync_round(&env);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 1;
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &flt);
		}
		env_create_and_finish(&env, "new-mk-diff", "R1", "mk_diff.txt", "local-diff", 10U, 500);
		env_bypass_debounce_and_send(&env);
		if (unsure_mode != 0) {
			fake_clock_advance(10000LL);
			env_bypass_debounce_and_send(&env);
		}
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		cl_engine_conflict_name(env.acct, "mk_diff.txt", 0, 1U, cname);
		CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
		CHECK(mi.len == 10U && memcmp(mi.bytes, "local-diff", 10U) == 0);
		free(mi.bytes);

		/* 3. MAKE file | same name folder -> conflict name + AGAIN. */
		CHECK(cl_model_mkdir(&model, "R1", "mk_f_vs_d", did) == 0);
		env_sync_round(&env);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 1;
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &flt);
		}
		env_create_and_finish(&env, "new-mk-fvd", "R1", "mk_f_vs_d", "f-body", 6U, 500);
		env_bypass_debounce_and_send(&env);
		if (unsure_mode != 0) {
			fake_clock_advance(10000LL);
			env_bypass_debounce_and_send(&env);
		}
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		cl_engine_conflict_name(env.acct, "mk_f_vs_d", 0, 1U, cname);
		CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
		CHECK(mi.kind == (unsigned)CL_FILE && mi.len == 6U);
		free(mi.bytes);

		/* 4. MAKE file | same name taken by another local object -> conflict name. */
		CHECK(cl_model_put_file(&model, "R1", "mk_taken.txt", "taken-body", 10U, 500, fid) == 0);
		env_sync_round(&env);
		{
			struct cl_copy cpy;
			struct cl_ranges r;
			struct cl_write as;
			struct cl_write wr;
			int cfd;

			cfd = -1;
			memset(&cpy, 0, sizeof(cpy));
			CHECK(cl_store_new_copy(env.store, fid, "v0", 10ULL, &cfd, &cpy) == 0);
			write_all_fd(cfd, "taken-body", 10U);
			(void)close(cfd);
			memset(&r, 0, sizeof(r));
			r.whole = 1U;
			CHECK(cl_store_filled(env.store, fid, cpy.file, &r,
					      "0000000000000000000000000000000000000000000000000000000000000000") == 0);
			cl_ranges_clear(&r);
			memset(&as, 0, sizeof(as));
			as.file = cpy.file;
			as.object = fid;
			as.base = "v0";
			as.parent = "R1";
			as.name = "mk_taken.txt";
			as.modified = 500;
			CHECK(cl_store_modify(env.store, &as, &wr) == 0);
			cl_copy_clear(&cpy);

			if (unsure_mode != 0) {
				memset(&flt, 0, sizeof(flt));
				flt.op_filter = 1;
				flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
				cl_model_add_fault(&model, &flt);
			}
			env_create_and_finish(&env, "new-mk-taken", "R1", "mk_taken.txt", "taken-body", 10U, 500);
			env_bypass_debounce_and_send(&env);
			if (unsure_mode != 0) {
				fake_clock_advance(10000LL);
				env_bypass_debounce_and_send(&env);
			}
			ol_queue_counts(env.queue, &w, &b);
			CHECK(w == 0U && b == 0U);
			cl_engine_conflict_name(env.acct, "mk_taken.txt", 0, 1U, cname);
			CHECK(cl_model_count_live(&model, "R1", cname) == 1U);
			CHECK(cl_store_drop(env.store, wr.file, CL_WHY_DISCARDED) == 0);
			cl_write_clear(&wr);
		}

		/* 5. MAKE folder | same name folder -> DONE (children move inside). */
		CHECK(cl_model_mkdir(&model, "R1", "mk_dfold", did) == 0);
		env_sync_round(&env);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 1;
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &flt);
		}
		env_add_simple(&env, "new-mk-dfold", CL_MAKE, 1, "R1", "mk_dfold", "", NULL, NULL, NULL, 0, &seq);
		env_create_and_finish(&env, "new-mk-dfold-kid", "new-mk-dfold", "kid.txt", "kid", 3U, 500);
		env_bypass_debounce_and_send(&env);
		if (unsure_mode != 0) {
			fake_clock_advance(10000LL);
			env_bypass_debounce_and_send(&env);
		}
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		CHECK(cl_model_count_live(&model, "R1", "mk_dfold") == 1U);
		CHECK(cl_model_find_live(&model, did, "kid.txt", &mi) == 0);
		free(mi.bytes);

		/* 6. MAKE folder | same name file -> conflict name + AGAIN. */
		CHECK(cl_model_put_file(&model, "R1", "mk_d_vs_f", "file", 4U, 500, fid) == 0);
		env_sync_round(&env);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 1;
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &flt);
		}
		env_add_simple(&env, "new-mk-dvf", CL_MAKE, 1, "R1", "mk_d_vs_f", "", NULL, NULL, NULL, 0, &seq);
		env_bypass_debounce_and_send(&env);
		if (unsure_mode != 0) {
			fake_clock_advance(10000LL);
			env_bypass_debounce_and_send(&env);
		}
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		cl_engine_conflict_name(env.acct, "mk_d_vs_f", 1, 1U, cname);
		CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
		CHECK(mi.kind == (unsigned)CL_FOLDER);
		free(mi.bytes);

		/* 7. MAKE | nothing at name (transient conflict race) -> AGAIN as-is. */
		memset(&flt, 0, sizeof(flt));
		flt.op_filter = 1;
		(void)snprintf(flt.target_name, sizeof(flt.target_name), "mk_ghost.txt");
		flt.kind = CL_MODEL_FAULT_OUTCOME;
		flt.outcome_kind = OL_CONFLICT;
		cl_model_add_fault(&model, &flt);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 1;
			(void)snprintf(flt.target_name, sizeof(flt.target_name), "mk_ghost.txt");
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &flt);
		}
		env_create_and_finish(&env, "new-mk-ghost", "R1", "mk_ghost.txt", "ghost", 5U, 500);
		env_bypass_debounce_and_send(&env);
		fake_clock_advance(10000LL);
		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		CHECK(cl_model_count_live(&model, "R1", "mk_ghost.txt") == 1U);

		/* 8. CONTENT | missing (NULL parent/name uses item, set parent/name uses edit). */
		CHECK(cl_model_put_file(&model, "R1", "cnt_gone1.txt", "v1", 2U, 500, fid) == 0);
		CHECK(cl_model_mkdir(&model, "R1", "cnt_sub", did) == 0);
		CHECK(cl_model_put_file(&model, "R1", "cnt_gone2.txt", "v1", 2U, 500, fid2) == 0);
		env_sync_round(&env);
		CHECK(cl_model_get_item(&model, fid, &mi) == 0);
		env_modify_and_finish(&env, fid, mi.version, NULL, "R1", "cnt_gone1.txt", "reborn1", 7U, 510);
		free(mi.bytes);
		CHECK(cl_model_get_item(&model, fid2, &mi) == 0);
		env_modify_and_finish(&env, fid2, mi.version, NULL, "R1", "cnt_gone2.txt", "reborn2", 7U, 510);
		env_add_simple(&env, fid2, CL_MOVE, 0, did, "cnt_moved.txt", mi.version, NULL, NULL, NULL, 0, &seq);
		free(mi.bytes);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 2;
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &flt);
			cl_model_add_fault(&model, &flt);
			env_bypass_debounce_and_send(&env);
		}
		CHECK(cl_model_trash(&model, fid) == 0);
		CHECK(cl_model_trash(&model, fid2) == 0);
		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		CHECK(cl_model_find_live(&model, "R1", "cnt_gone1.txt", &mi) == 0);
		CHECK(mi.len == 7U && memcmp(mi.bytes, "reborn1", 7U) == 0);
		free(mi.bytes);
		CHECK(cl_model_find_live(&model, did, "cnt_moved.txt", &mi) == 0);
		CHECK(mi.len == 7U && memcmp(mi.bytes, "reborn2", 7U) == 0);
		free(mi.bytes);

		/* 9. CONTENT | not ours with replaces x -> forks conflict name, x untouched! */
		CHECK(cl_model_put_file(&model, "R1", "cnt_src.txt", "s1", 2U, 500, fid) == 0);
		CHECK(cl_model_put_file(&model, "R1", "cnt_x.txt", "x-stay", 6U, 500, fid2) == 0);
		env_sync_round(&env);
		CHECK(cl_model_get_item(&model, fid, &mi) == 0);
		{
			struct cl_model_item xmi;

			CHECK(cl_model_get_item(&model, fid2, &xmi) == 0);
			env_modify_and_finish(&env, fid, mi.version, NULL, "R1", "cnt_src.txt", "s-local", 7U, 520);
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 2;
			flt.kind = CL_MODEL_FAULT_OUTCOME;
			flt.outcome_kind = OL_REFUSED;
			(void)snprintf(flt.word, sizeof(flt.word), "locked");
			cl_model_add_fault(&model, &flt);
			env_bypass_debounce_and_send(&env);
			env_add_simple(&env, fid, CL_MOVE, 0, "R1", "cnt_x.txt", "", NULL, fid2, xmi.version, 0, &seq);
			free(xmi.bytes);
		}
		free(mi.bytes);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 6;
			flt.kind = CL_MODEL_FAULT_OUTCOME;
			flt.outcome_kind = OL_UNKNOWN;
			cl_model_add_fault(&model, &flt);
			env_bypass_debounce_and_send(&env);
		}
		CHECK(cl_model_update_file(&model, fid, "s-remote", 8U, 515) == 0);
		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		CHECK(cl_model_find_live(&model, "R1", "cnt_x.txt", &mi) == 0);
		CHECK(mi.len == 6U && memcmp(mi.bytes, "x-stay", 6U) == 0);
		free(mi.bytes);
		cl_engine_conflict_name(env.acct, "cnt_x.txt", 0, 1U, cname);
		CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
		CHECK(mi.len == 7U && memcmp(mi.bytes, "s-local", 7U) == 0);
		free(mi.bytes);

		/* 10. MOVE | missing on service -> DONE, i/ item deleted. */
		CHECK(cl_model_put_file(&model, "R1", "mv_gone.txt", "mg", 2U, 500, fid) == 0);
		env_sync_round(&env);
		env_add_simple(&env, fid, CL_MOVE, 0, "R1", "mv_gone2.txt", "", NULL, NULL, NULL, 0, &seq);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 6;
			flt.kind = CL_MODEL_FAULT_OUTCOME;
			flt.outcome_kind = OL_UNKNOWN;
			cl_model_add_fault(&model, &flt);
			env_bypass_debounce_and_send(&env);
		}
		CHECK(cl_model_trash(&model, fid) == 0);
		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		{
			struct cl_seen seen;
			char ikey[OL_DB_KEY_MAX + 1U];
			void *raw;
			size_t rlen;

			CHECK(ol_key(ikey, sizeof(ikey), "drive", fid) == 0);
			raw = NULL;
			rlen = 0U;
			CHECK(ol_db_get(env.db, ikey, &raw, &rlen) == ENOENT);
			cl_account_lock(env.acct);
			CHECK(cl_tree_get(env.acct->tree, fid, &seen) == ENOENT);
			cl_account_unlock(env.acct);
		}

		/* 11. MOVE & CONTENT(ours) | x version mismatch -> drop x, conflict name. */
		CHECK(cl_model_put_file(&model, "R1", "mvx_s.txt", "mvx", 3U, 500, fid) == 0);
		CHECK(cl_model_put_file(&model, "R1", "mvx_d.txt", "d-v1", 4U, 500, fid2) == 0);
		env_sync_round(&env);
		CHECK(cl_model_get_item(&model, fid2, &mi) == 0);
		env_add_simple(&env, fid, CL_MOVE, 0, "R1", "mvx_d.txt", "", NULL, fid2, mi.version, 0, &seq);
		free(mi.bytes);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 6;
			flt.kind = CL_MODEL_FAULT_OUTCOME;
			flt.outcome_kind = OL_UNKNOWN;
			cl_model_add_fault(&model, &flt);
			env_bypass_debounce_and_send(&env);
		}
		CHECK(cl_model_update_file(&model, fid2, "d-v2", 4U, 510) == 0);
		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		CHECK(cl_model_find_live(&model, "R1", "mvx_d.txt", &mi) == 0);
		CHECK(mi.len == 4U && memcmp(mi.bytes, "d-v2", 4U) == 0);
		free(mi.bytes);
		cl_engine_conflict_name(env.acct, "mvx_d.txt", 0, 1U, cname);
		CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
		CHECK(mi.len == 3U && memcmp(mi.bytes, "mvx", 3U) == 0);
		free(mi.bytes);

		/* 12. MOVE | dest held by another & transient conflict (neither). */
		CHECK(cl_model_put_file(&model, "R1", "mv_src.txt", "ms", 2U, 500, fid) == 0);
		env_sync_round(&env);
		env_add_simple(&env, fid, CL_MOVE, 0, "R1", "mv_dst.txt", "", NULL, NULL, NULL, 0, &seq);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 6;
			flt.kind = CL_MODEL_FAULT_OUTCOME;
			flt.outcome_kind = OL_UNKNOWN;
			cl_model_add_fault(&model, &flt);
			env_bypass_debounce_and_send(&env);
		}
		CHECK(cl_model_put_file(&model, "R1", "mv_dst.txt", "holder", 6U, 505, fid2) == 0);
		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		cl_engine_conflict_name(env.acct, "mv_dst.txt", 0, 1U, cname);
		CHECK(cl_model_count_live(&model, "R1", cname) == 1U);

		memset(&flt, 0, sizeof(flt));
		flt.op_filter = 3;
		flt.kind = CL_MODEL_FAULT_OUTCOME;
		flt.outcome_kind = OL_CONFLICT;
		cl_model_add_fault(&model, &flt);
		env_add_simple(&env, fid, CL_MOVE, 0, "R1", "mv_clean.txt", "", NULL, NULL, NULL, 0, &seq);
		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		CHECK(cl_model_count_live(&model, "R1", "mv_clean.txt") == 1U);

		/* 13. REMOVE | not ours -> DONE, item restored in tree. */
		CHECK(cl_model_put_file(&model, "R1", "rm_keep.txt", "rk1", 3U, 500, fid) == 0);
		env_sync_round(&env);
		CHECK(cl_model_get_item(&model, fid, &mi) == 0);
		env_add_simple(&env, fid, CL_REMOVE, 0, NULL, NULL, mi.version, NULL, NULL, NULL, 0, &seq);
		free(mi.bytes);
		if (unsure_mode != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 4;
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &flt);
			env_bypass_debounce_and_send(&env);
		}
		CHECK(cl_model_update_file(&model, fid, "rk2", 3U, 510) == 0);
		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		CHECK(cl_model_count_live(&model, "R1", "rm_keep.txt") == 1U);
		{
			struct cl_seen seen;

			cl_account_lock(env.acct);
			CHECK(cl_tree_get(env.acct->tree, fid, &seen) == 0);
			cl_account_unlock(env.acct);
		}

		env_close(&env);
		cl_model_destroy(&model);
	}

	/* Conflict name overlap (4x in same minute + name already ending in conflict tag). */
	{
		struct cl_model model;
		struct test_env env;
		char fid[128];
		char cname[256];
		struct cl_model_item mi;
		size_t w;
		size_t b;

		cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
		model.now_wall = fake_wall_now;
		env_open(&env, base, "g8_ov", &model, 1, 0);
		env_sync_round(&env);

		CHECK(cl_model_put_file(&model, "R1", "ov.txt", "base", 4U, 500, fid) == 0);
		env_sync_round(&env);
		fake_clock_advance((60LL - (fake_wall_now() % 60LL)) * 1000LL);

		for (i = 0; i < 4; i++) {
			char obj[32];
			char body[32];

			(void)snprintf(obj, sizeof(obj), "new-ov%d", i);
			(void)snprintf(body, sizeof(body), "ov-%d", i);
			env_create_and_finish(&env, obj, "R1", "ov.txt", body, strlen(body), 500);
			env_bypass_debounce_and_send_wall(&env, 1LL);
		}
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		for (i = 1; i <= 4; i++) {
			cl_engine_conflict_name(env.acct, "ov.txt", 0, (unsigned)i, cname);
			CHECK(cl_model_count_live(&model, "R1", cname) == 1U);
		}

		/* Conflict on an item already named "ov (conflict ...).txt" replaces tag -> " 5". */
		cl_engine_conflict_name(env.acct, "ov.txt", 0, 1U, cname);
		CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
		env_sync_round(&env);
		CHECK(cl_model_update_file(&model, mi.id, "ov-1-remote", 11U, 520) == 0);
		env_modify_and_finish(&env, mi.id, mi.version, NULL, "R1", cname, "ov-1-local", 10U, 525);
		free(mi.bytes);
		env_bypass_debounce_and_send_wall(&env, 1LL);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		cl_engine_conflict_name(env.acct, "ov.txt", 0, 5U, cname);
		CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
		CHECK(mi.len == 10U && memcmp(mi.bytes, "ov-1-local", 10U) == 0);
		free(mi.bytes);

		env_close(&env);
		cl_model_destroy(&model);
	}

	/* cl_account_became dual-k/w split: from and to both have k/w when MAKE adopts to. */
	{
		struct cl_model model;
		struct test_env env;
		char fid[128];
		struct cl_model_item mi;
		struct cl_copy cpy_to;
		struct cl_copy cpy_from;
		struct cl_ranges r;
		struct cl_write as;
		struct cl_write wr_to;
		struct cl_write wr_from;
		struct cl_store_result sres;
		int cfd;
		int shared;
		size_t w;
		size_t b;
		char cname[256];
		int64_t next_time;
		int again;

		cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
		model.now_wall = fake_wall_now;
		env_open(&env, base, "g8_dual", &model, 1, 0);
		env_sync_round(&env);

		CHECK(cl_model_put_file(&model, "R1", "dual.txt", "same", 4U, 500, fid) == 0);
		env_sync_round(&env);
		CHECK(cl_model_get_item(&model, fid, &mi) == 0);

		/* Queues MAKE on new-dual matching remote dual.txt. */
		env_create_and_finish(&env, "new-dual", "R1", "dual.txt", "same", 4U, 500);

		/* Opens active k/w on from (new-dual) before MAKE commits a/new-dual -> fid. */
		cfd = -1;
		memset(&r, 0, sizeof(r));
		r.whole = 1U;
		memset(&cpy_from, 0, sizeof(cpy_from));
		CHECK(cl_store_new_copy(env.store, "new-dual", "", 4ULL, &cfd, &cpy_from) == 0);
		write_all_fd(cfd, "same", 4U);
		(void)close(cfd);
		CHECK(cl_store_filled(env.store, "new-dual", cpy_from.file, &r,
				      "0000000000000000000000000000000000000000000000000000000000000000") == 0);
		memset(&as, 0, sizeof(as));
		as.file = cpy_from.file;
		as.object = "new-dual";
		as.parent = "R1";
		as.name = "dual.txt";
		as.modified = 515;
		CHECK(cl_store_modify(env.store, &as, &wr_from) == 0);
		cl_copy_clear(&cpy_from);

		(void)snprintf(env.open_objs[env.open_count++], 128U, "new-dual");

		/* Runs queue step once so MAKE adopts fid without yet running account sync. */
		fake_clock_advance(15000LL);
		env_fast_forward_queue_timers(&env);
		next_time = 0;
		again = 0;
		CHECK(ol_queue_run(env.queue, NULL, &next_time, &again) == 0);

		/* Opens active k/w on to (fid) before account sync applies a/new-dual -> fid. */
		cfd = -1;
		memset(&cpy_to, 0, sizeof(cpy_to));
		CHECK(cl_store_new_copy(env.store, fid, mi.version, 4ULL, &cfd, &cpy_to) == 0);
		write_all_fd(cfd, "same", 4U);
		(void)close(cfd);
		CHECK(cl_store_filled(env.store, fid, cpy_to.file, &r,
				      "0000000000000000000000000000000000000000000000000000000000000000") == 0);
		cl_ranges_clear(&r);
		memset(&as, 0, sizeof(as));
		as.file = cpy_to.file;
		as.object = fid;
		as.base = mi.version;
		as.parent = "R1";
		as.name = "dual.txt";
		as.modified = 510;
		CHECK(cl_store_modify(env.store, &as, &wr_to) == 0);
		cl_copy_clear(&cpy_to);
		free(mi.bytes);

		/* Account sync processes a/new-dual -> fid and forks new-dual's k/w. */
		cl_account_lock(env.acct);
		cl_account_unlock(env.acct);
		CHECK(strncmp(env.open_objs[0], "new-", 4U) == 0);
		CHECK(strcmp(env.open_objs[0], "new-dual") != 0);

		/* Finishes both writes and confirms both contents reach service. */
		cfd = -1;
		shared = 0;
		CHECK(cl_store_open_write(env.store, wr_to.file, &cfd, &shared) == 0);
		CHECK(ftruncate(cfd, 0) == 0);
		write_all_fd(cfd, "to-edit", 7U);
		(void)close(cfd);
		CHECK(cl_store_finish(env.store, wr_to.file, 0, NULL, &sres) == 0);

		cfd = -1;
		shared = 0;
		CHECK(cl_store_open_write(env.store, wr_from.file, &cfd, &shared) == 0);
		CHECK(ftruncate(cfd, 0) == 0);
		write_all_fd(cfd, "from-edit", 9U);
		(void)close(cfd);
		CHECK(cl_store_finish(env.store, wr_from.file, 0, NULL, &sres) == 0);

		cl_write_clear(&wr_to);
		cl_write_clear(&wr_from);

		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		CHECK(cl_model_find_live(&model, "R1", "dual.txt", &mi) == 0);
		CHECK(mi.len == 7U && memcmp(mi.bytes, "to-edit", 7U) == 0);
		free(mi.bytes);
		cl_engine_conflict_name(env.acct, "dual.txt", 0, 1U, cname);
		CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
		CHECK(mi.len == 9U && memcmp(mi.bytes, "from-edit", 9U) == 0);
		free(mi.bytes);

		env_close(&env);
		cl_model_destroy(&model);
	}
}

/*
 * Test 9: stuck_then_changed across blocked words, prior states, prior ops,
 * later ops, and add timing (while sending vs after blocked).
 */
static void
test_group9_stuck_then_changed(const char *base)
{
	static const char *const words[8] = {
		"name", "gone", "read_only", "large", "locked", "stalled", "failing", "conflict"
	};
	int wi;
	int prior_state;
	int op_kind;
	int later_kind;
	int timing;
	size_t conflicts_before;
	int kept_both;
	int settled;
	struct cl_model model;
	struct test_env env;
	char sub_dir[128];
	char ro_dir[128];
	char x_id[128];

	g_skip_fsync = 1;
	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	model.advance_clock = fake_clock_advance;
	env_open(&env, base, "g9", &model, 1, 0);
	env_sync_round(&env);
	CHECK(cl_model_mkdir(&model, "R1", "sub_ok", sub_dir) == 0);
	CHECK(cl_model_mkdir(&model, "R1", "ro_dir", ro_dir) == 0);
	CHECK(cl_model_put_file(&model, "R1", "x_target.txt", "xt", 2U, 100, x_id) == 0);
	env_sync_round(&env);

	conflicts_before = 0U;
	for (wi = 0; wi < 8; wi++) {
		const char *word;

		word = words[wi];
		for (prior_state = 0; prior_state < 3; prior_state++) {
			for (op_kind = 0; op_kind < 3; op_kind++) {
				for (later_kind = 0; later_kind < 5; later_kind++) {
					for (timing = 0; timing < 2; timing++) {
						char obj[128];
						char nm[128];
						char p0[128];
						char n0[160];
						char rep_id[128];
						char rep_nm[160];
						char fixed_nm[160];
						char now_ver[64];
						struct cl_model_item mi;
						struct cl_model_fault flt;
						uint64_t seq;
						size_t w;
						size_t b;
						int fixable;
						char *cur_ver;

						(void)snprintf(nm, sizeof(nm), "st_%d_%d_%d_%d_%d.txt",
							       wi, prior_state, op_kind, later_kind, timing);
						cl_model_clear_faults(&model);

						if (op_kind == 0) {
							(void)snprintf(obj, sizeof(obj), "new-st-%d-%d-%d-%d-%d",
								       wi, prior_state, op_kind, later_kind, timing);
						} else {
							CHECK(cl_model_put_file(&model, "R1", nm, "base", 4U, 100, obj) == 0);
							env_sync_round(&env);
						}

						/* Injects prior_state: 0=never reached, 1=cut_after, 2=cut_before. */
						if (prior_state == 1) {
							memset(&flt, 0, sizeof(flt));
							flt.op_filter = (op_kind == 0) ? 1 : ((op_kind == 1) ? 2 : 3);
							flt.kind = CL_MODEL_FAULT_CUT_AFTER;
							cl_model_add_fault(&model, &flt);
						} else if (prior_state == 2) {
							memset(&flt, 0, sizeof(flt));
							flt.op_filter = (op_kind == 0) ? 1 : ((op_kind == 1) ? 2 : 3);
							flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
							cl_model_add_fault(&model, &flt);
						}

						/* Injects the blocking condition for word. */
						memset(&flt, 0, sizeof(flt));
						flt.op_filter = (op_kind == 0) ? 1 : ((op_kind == 1) ? 2 : 3);
						flt.sticky = 1;
						if (strcmp(word, "stalled") == 0) {
							if (op_kind == 2) {
								/* MOVE cannot stall mid-stream: use failing outcome. */
								flt.kind = CL_MODEL_FAULT_OUTCOME;
								flt.outcome_kind = OL_FAILED;
							} else {
								flt.kind = CL_MODEL_FAULT_CUT_MID;
								flt.cut_mid_bytes = 0ULL;
								flt.advance_mono_ms = 600000LL;
							}
						} else if (strcmp(word, "failing") == 0) {
							flt.kind = CL_MODEL_FAULT_OUTCOME;
							flt.outcome_kind = OL_FAILED;
						} else if (strcmp(word, "conflict") == 0) {
							flt.kind = CL_MODEL_FAULT_OUTCOME;
							flt.outcome_kind = OL_CONFLICT;
						} else {
							flt.kind = CL_MODEL_FAULT_OUTCOME;
							flt.outcome_kind = OL_REFUSED;
							(void)snprintf(flt.word, sizeof(flt.word), "%s", word);
						}

						if (strcmp(word, "name") == 0 && (op_kind == 0 || op_kind == 2)) {
							/* Uses a real invalid name unless cut_after needs remote item first. */
							if (prior_state == 1) {
								cl_model_add_fault(&model, &flt);
							}
						} else if (strcmp(word, "gone") == 0 && (op_kind == 0 || op_kind == 2) &&
							   prior_state == 0) {
							/* Uses missing new- parent for MAKE/MOVE. */
						} else {
							cl_model_add_fault(&model, &flt);
						}

						cur_ver = NULL;
						if (strcmp(word, "gone") == 0 && prior_state == 0 && op_kind != 1)
							(void)snprintf(p0, sizeof(p0), "new-no-parent");
						else
							(void)snprintf(p0, sizeof(p0), "R1");
						if (strcmp(word, "name") == 0 && prior_state != 1 && op_kind != 1)
							(void)snprintf(n0, sizeof(n0), "bad:nm.txt");
						else if (op_kind == 2)
							(void)snprintf(n0, sizeof(n0), "mv_%s", nm);
						else
							(void)snprintf(n0, sizeof(n0), "%s", nm);

						if (op_kind == 0) {
							env_create_and_finish(&env, obj, p0, n0, "init", 4U, 200);
						} else if (op_kind == 1) {
							CHECK(cl_model_get_item(&model, obj, &mi) == 0);
							cur_ver = strdup(mi.version);
							free(mi.bytes);
							env_modify_and_finish(&env, obj, cur_ver, NULL, p0, n0, "edit1", 5U, 210);
						} else {
							/* Records the version the user saw, as a later save names it. */
							CHECK(cl_model_get_item(&model, obj, &mi) == 0);
							cur_ver = strdup(mi.version);
							CHECK(cur_ver != NULL);
							free(mi.bytes);
							env_add_simple(&env, obj, CL_MOVE, 0, p0, n0, "", NULL, NULL, NULL, 0, &seq);
						}

						/*
						 * The version the user sees now, which a later save or
						 * removal names as its base.
						 */
						if (op_kind == 0)
							quickxor_version("init", 4U, now_ver);
						else if (op_kind == 1)
							quickxor_version("edit1", 5U, now_ver);
						else
							(void)snprintf(now_ver, sizeof(now_ver), "%s", cur_ver);

						if (timing == 0) {
							/* Runs one send step (for unsure/mid-sending state) before adding later op. */
							env_bypass_debounce_and_send(&env);
						} else {
							/* Drives all the way into blocked state before adding later op. */
							int step;

							for (step = 0; step < 6; step++) {
								fake_clock_advance(600000LL);
								env_bypass_debounce_and_send(&env);
							}
							ol_queue_counts(env.queue, &w, &b);
							CHECK(w == 0U);

							/*
							 * A content or a move the service accepted is found
							 * done by the next try. A creation asks again, and
							 * only a refused name lets it look for its own file.
							 */
							settled = (prior_state == 1 &&
								   (op_kind != 0 || strcmp(word, "conflict") == 0)) ? 1 : 0;
							CHECK(b == ((settled != 0) ? 0U : 1U));
						}

						/* Applies later_op (0=content, 1=rename, 2=move, 3=replaces, 4=remove). */
						fixable = 0;
						if (later_kind == 4) {
							env_add_simple(&env, obj, CL_REMOVE, 0, NULL, NULL, now_ver,
								       NULL, NULL, NULL, 0, &seq);
							fixable = 1;
							cl_model_clear_faults(&model);
						} else if (later_kind == 0) {
							env_modify_and_finish(&env, obj, now_ver,
									      NULL, p0, n0, "edit2", 5U, 220);
							if (strcmp(word, "large") == 0 || strcmp(word, "stalled") == 0 ||
							    strcmp(word, "failing") == 0 || strcmp(word, "conflict") == 0) {
								cl_model_clear_faults(&model);
								fixable = 1;
							}
						} else if (later_kind == 1) {
							char good_nm[160];

							(void)snprintf(good_nm, sizeof(good_nm), "fixed_%s", nm);
							env_add_simple(&env, obj, CL_MOVE, 0, p0, good_nm, "",
								       NULL, NULL, NULL, 0, &seq);
							if (strcmp(word, "name") == 0 || strcmp(word, "stalled") == 0 ||
							    strcmp(word, "failing") == 0 || strcmp(word, "conflict") == 0) {
								cl_model_clear_faults(&model);
								fixable = 1;
							}
						} else if (later_kind == 2) {
							env_add_simple(&env, obj, CL_MOVE, 0, sub_dir, n0, "",
								       NULL, NULL, NULL, 0, &seq);
							if (strcmp(word, "gone") == 0 || strcmp(word, "read_only") == 0 ||
							    strcmp(word, "stalled") == 0 || strcmp(word, "failing") == 0 ||
							    strcmp(word, "conflict") == 0) {
								cl_model_clear_faults(&model);
								fixable = 1;
							}
						} else {
							/* later_kind == 3: replaces (moving over a fresh target file). */
							(void)snprintf(rep_nm, sizeof(rep_nm), "rep_%s", nm);
							CHECK(cl_model_put_file(&model, "R1", rep_nm, "rx", 2U, 100, rep_id) == 0);
							env_sync_round(&env);
							CHECK(cl_model_get_item(&model, rep_id, &mi) == 0);
							env_add_simple(&env, obj, CL_MOVE, 0, "R1", rep_nm, "",
								       NULL, rep_id, mi.version, 0, &seq);
							free(mi.bytes);
							if (strcmp(word, "name") == 0 || strcmp(word, "gone") == 0 ||
							    strcmp(word, "stalled") == 0 || strcmp(word, "failing") == 0 ||
							    strcmp(word, "conflict") == 0) {
								cl_model_clear_faults(&model);
								fixable = 1;
							}
						}

						/*
						 * A first try the service accepted has already done what
						 * the fault refuses, so an operation that needs no second
						 * such call gets through whatever the word.
						 */
						if (prior_state == 1 &&
						    ((op_kind == 0 && later_kind != 4) ||
						     (op_kind == 1 && later_kind >= 1 && later_kind <= 3) ||
						     (op_kind == 2 && later_kind == 0)))
							fixable = 1;

						/* Advances clock and settles queue. */
						{
							int step;

							for (step = 0; step < 6; step++) {
								fake_clock_advance(600000LL);
								env_bypass_debounce_and_send(&env);
							}
						}

						ol_queue_counts(env.queue, &w, &b);
						CHECK(w == 0U);
						/*
						 * A replacement joined into a creation keeps both files:
						 * the target stays and ours takes a conflict name. One
						 * queued after the creation replaces the target. The mount
						 * saves over the target instead of joining.
						 */
						kept_both = 0;
						if (op_kind == 0 && later_kind == 3 && fixable != 0 &&
						    model_conflict_copies(&model) == conflicts_before + 1U) {
							kept_both = 1;
							conflicts_before++;
						}
						CHECK(model_conflict_copies(&model) == conflicts_before);
						if (fixable != 0) {
							const char *want;

							CHECK(b == 0U);
							want = (op_kind == 0) ? "init" : ((op_kind == 1) ? "edit1" : "base");
							(void)snprintf(fixed_nm, sizeof(fixed_nm), "fixed_%s", nm);
							if (later_kind == 0) {
								check_model_file(&model, "R1", n0, "edit2");
							} else if (later_kind == 1) {
								check_model_file(&model, "R1", fixed_nm, want);
								CHECK(cl_model_count_live(&model, "R1", nm) == 0U);
							} else if (later_kind == 2) {
								check_model_file(&model, sub_dir, n0, want);
								CHECK(cl_model_count_live(&model, "R1", nm) == 0U);
							} else if (later_kind == 3 && kept_both != 0) {
								check_model_file(&model, "R1", rep_nm, "rx");
								CHECK(cl_model_count_live(&model, "R1", nm) == 0U);
								CHECK(cl_model_has_bytes(&model, "init", 4U) == 1);
							} else if (later_kind == 3) {
								check_model_file(&model, "R1", rep_nm, want);
								CHECK(cl_model_count_live(&model, "R1", nm) == 0U);
							} else {
								CHECK(cl_model_count_live(&model, "R1", nm) == 0U);
								CHECK(cl_model_count_live(&model, "R1", n0) == 0U);
							}
						} else {
							struct ol_change bch;

							CHECK(b == 1U);
							CHECK(ol_queue_next(env.queue, NULL, 0ULL, &bch) == 0);
							CHECK(ol_queue_discard(env.queue, bch.seq) == 0);
							ol_change_clear(&bch);
							cl_account_lock(env.acct);
							cl_account_unlock(env.acct);
						}
						free(cur_ver);
					}
				}
			}
		}
	}

	g_skip_fsync = 0;
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * Test 10: removed_there_changed_here, changed_there_removed_here,
 * same_name_made_twice, replaced_thing_changed_there, folder_emptied_while_filled_there.
 */
static void
test_group10_race_scenarios(const char *base)
{
	struct cl_model model;
	struct test_env m1;
	struct test_env m2;
	char fid[128];
	char fid2[128];
	char did[128];
	struct cl_model_item mi;
	size_t w;
	size_t b;
	uint64_t seq;
	char cname[256];
	uint8_t twin_a[320];
	uint8_t twin_b[320];
	size_t i;

	for (i = 0U; i < sizeof(twin_a); i++) {
		twin_a[i] = (uint8_t)('a' + (i % 26U));
		twin_b[i] = twin_a[i];
	}
	twin_b[0] ^= 0x01U;
	twin_b[160] ^= 0x01U;

	/* 10a: OneDrive ('q') scenarios. */
	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	env_open(&m1, base, "g10_m1", &model, 1, 0);
	env_open(&m2, base, "g10_m2", &model, 1, 0);
	env_sync_round(&m1);
	env_sync_round(&m2);

	/* removed_there_changed_here & changed_there_removed_here (both orders). */
	CHECK(cl_model_put_file(&model, "R1", "r_vs_c1.txt", "orig1", 5U, 100, fid) == 0);
	CHECK(cl_model_put_file(&model, "R1", "r_vs_c2.txt", "orig2", 5U, 100, fid2) == 0);
	env_sync_round(&m1);
	env_sync_round(&m2);

	/* Order A: m2 removes first, m1 edits after -> edit wins. */
	CHECK(cl_model_get_item(&model, fid, &mi) == 0);
	env_add_simple(&m2, fid, CL_REMOVE, 0, NULL, NULL, mi.version, NULL, NULL, NULL, 0, &seq);
	env_bypass_debounce_and_send(&m2);
	env_modify_and_finish(&m1, fid, mi.version, NULL, "R1", "r_vs_c1.txt", "edited-wins-1", 13U, 110);
	free(mi.bytes);
	env_bypass_debounce_and_send(&m1);
	CHECK(cl_model_find_live(&model, "R1", "r_vs_c1.txt", &mi) == 0);
	CHECK(mi.len == 13U && memcmp(mi.bytes, "edited-wins-1", 13U) == 0);
	free(mi.bytes);

	/* Order B: m1 edits first, m2 removes after -> edit wins (REMOVE sees not-ours -> restores). */
	CHECK(cl_model_get_item(&model, fid2, &mi) == 0);
	env_modify_and_finish(&m1, fid2, mi.version, NULL, "R1", "r_vs_c2.txt", "edited-wins-2", 13U, 110);
	env_bypass_debounce_and_send(&m1);
	env_add_simple(&m2, fid2, CL_REMOVE, 0, NULL, NULL, mi.version, NULL, NULL, NULL, 0, &seq);
	free(mi.bytes);
	env_bypass_debounce_and_send(&m2);
	CHECK(cl_model_find_live(&model, "R1", "r_vs_c2.txt", &mi) == 0);
	CHECK(mi.len == 13U && memcmp(mi.bytes, "edited-wins-2", 13U) == 0);
	free(mi.bytes);

	/* same_name_made_twice: same (same/diff mtime), diff, and twin hash (diff mtime). */
	env_create_and_finish(&m1, "new-sn1", "R1", "twice_same.txt", "same-x", 6U, 200);
	env_bypass_debounce_and_send(&m1);
	env_create_and_finish(&m2, "new-sn1b", "R1", "twice_same.txt", "same-x", 6U, 200);
	env_bypass_debounce_and_send(&m2);
	CHECK(cl_model_count_live(&model, "R1", "twice_same.txt") == 1U);
	cl_engine_conflict_name(m2.acct, "twice_same.txt", 0, 1U, cname);
	CHECK(cl_model_count_live(&model, "R1", cname) == 0U);

	env_create_and_finish(&m1, "new-sn2", "R1", "twice_mtime.txt", "same-y", 6U, 200);
	env_bypass_debounce_and_send(&m1);
	env_create_and_finish(&m2, "new-sn2b", "R1", "twice_mtime.txt", "same-y", 6U, 210);
	env_bypass_debounce_and_send(&m2);
	cl_engine_conflict_name(m2.acct, "twice_mtime.txt", 0, 1U, cname);
	CHECK(cl_model_count_live(&model, "R1", cname) == 1U);

	env_create_and_finish(&m1, "new-sn3", "R1", "twice_twin.bin", twin_a, sizeof(twin_a), 200);
	env_bypass_debounce_and_send(&m1);
	env_create_and_finish(&m2, "new-sn3b", "R1", "twice_twin.bin", twin_b, sizeof(twin_b), 205);
	env_bypass_debounce_and_send(&m2);
	cl_engine_conflict_name(m2.acct, "twice_twin.bin", 0, 1U, cname);
	CHECK(cl_model_find_live(&model, "R1", cname, &mi) == 0);
	CHECK(mi.len == sizeof(twin_b) && memcmp(mi.bytes, twin_b, sizeof(twin_b)) == 0);
	free(mi.bytes);

	/* replaced_thing_changed_there: D changed vs S content changed -> D remains in tree. */
	CHECK(cl_model_put_file(&model, "R1", "rep_S.txt", "s-orig", 6U, 300, fid) == 0);
	CHECK(cl_model_put_file(&model, "R1", "rep_D.txt", "d-orig", 6U, 300, fid2) == 0);
	env_sync_round(&m1);
	env_sync_round(&m2);
	CHECK(cl_model_get_item(&model, fid, &mi) == 0);
	{
		struct cl_model_item dmi;
		struct cl_model_fault flt;

		CHECK(cl_model_get_item(&model, fid2, &dmi) == 0);
		env_modify_and_finish(&m1, fid, mi.version, NULL, "R1", "rep_S.txt", "s-new", 5U, 310);
		memset(&flt, 0, sizeof(flt));
		flt.op_filter = 2;
		flt.kind = CL_MODEL_FAULT_OUTCOME;
		flt.outcome_kind = OL_REFUSED;
		(void)snprintf(flt.word, sizeof(flt.word), "locked");
		cl_model_add_fault(&model, &flt);
		env_bypass_debounce_and_send(&m1);
		env_add_simple(&m1, fid, CL_MOVE, 0, "R1", "rep_D.txt", "", NULL, fid2, dmi.version, 0, &seq);
		free(dmi.bytes);
	}
	free(mi.bytes);
	/* S changes remotely before m1 uploads -> S forks to conflict name, D remains! */
	CHECK(cl_model_update_file(&model, fid, "s-there", 7U, 305) == 0);
	env_bypass_debounce_and_send(&m1);
	env_sync_round(&m1);
	CHECK(cl_model_find_live(&model, "R1", "rep_D.txt", &mi) == 0);
	CHECK(mi.len == 6U && memcmp(mi.bytes, "d-orig", 6U) == 0);
	free(mi.bytes);
	{
		struct cl_seen seen;

		cl_account_lock(m1.acct);
		CHECK(cl_tree_get(m1.acct->tree, fid2, &seen) == 0);
		cl_account_unlock(m1.acct);
	}

	/* folder_emptied_while_filled_there. */
	CHECK(cl_model_mkdir(&model, "R1", "fld_race", did) == 0);
	env_sync_round(&m1);
	env_add_simple(&m1, did, CL_REMOVE, 1, NULL, NULL, "", NULL, NULL, NULL, 0, &seq);
	CHECK(cl_model_put_file(&model, did, "added_there.txt", "hi", 2U, 400, fid) == 0);
	env_bypass_debounce_and_send(&m1);
	ol_queue_counts(m1.queue, &w, &b);
	CHECK(w == 0U && b == 0U);
	env_sync_round(&m1);
	{
		struct cl_seen seen;

		cl_account_lock(m1.acct);
		CHECK(cl_tree_get(m1.acct->tree, did, &seen) == 0);
		CHECK(cl_tree_get(m1.acct->tree, fid, &seen) == 0);
		cl_account_unlock(m1.acct);
	}

	env_close(&m1);
	env_close(&m2);
	cl_model_destroy(&model);
}

/*
 * Test 11: forked_killed at steps 1..6 (0..3 followers, retry after new save),
 * forked_after_kill (follower already done/discarded), and forked_while_open.
 */
static void
test_group11_forked_killed(const char *base)
{
	static const char *const stop_tags[8] = {
		"fork_after_step1",
		"fork_after_step2",
		"fork_after_step3",
		"fork_after_step4_add",
		"fork_after_step6_discard",
		"fork_after_step5_store",
		"fork_after_step5_tree",
		"fork_before_done"
	};
	int ti;
	int fcnt;
	int k;

	/* 11a: SIGKILL at every stop tag with 0..3 followers, then reopen & settle. */
	for (ti = 0; ti < 8; ti++) {
		for (fcnt = 0; fcnt <= 3; fcnt++) {
			struct cl_model model;
			struct test_env env;
			struct cl_model_fault flt;
			char sub[64];
			char fid[128];
			char rx_id[128];
			struct cl_model_item mi;
			char *ver;
			char local0[64];
			char local1[64];
			pid_t pid;
			int status;
			size_t w;
			size_t b;
			uint64_t fseq;

			if ((ti == 3 || ti == 4) && fcnt == 0)
				continue;

			(void)snprintf(sub, sizeof(sub), "g11k_%d_%d", ti, fcnt);
			cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
			model.now_wall = fake_wall_now;
			env_open(&env, base, sub, &model, 1, 0);
			env_sync_round(&env);

			CHECK(cl_model_put_file(&model, "R1", "fk.txt", "v0", 2U, 100, fid) == 0);
			CHECK(cl_model_put_file(&model, "R1", "rx.txt", "rx", 2U, 100, rx_id) == 0);
			env_sync_round(&env);
			CHECK(cl_model_get_item(&model, fid, &mi) == 0);
			ver = strdup(mi.version);
			CHECK(ver != NULL);
			free(mi.bytes);
			quickxor_version("local-0", 7U, local0);
			quickxor_version("local-1", 7U, local1);

			/*
			 * Queues the content and tries it once without an answer, so
			 * that what follows waits behind it instead of joining it.
			 */
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 2;
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &flt);
			env_modify_and_finish(&env, fid, ver, NULL, "R1", "fk.txt", "local-0", 7U, 110);
			env_bypass_debounce_and_send(&env);
			cl_model_clear_faults(&model);

			/* 0..3 followers: a content, a save over rx.txt, a removal. */
			if (fcnt >= 1)
				env_modify_and_finish(&env, fid, local0, NULL, "R1", "fk.txt", "local-1", 7U, 120);
			if (fcnt >= 2) {
				CHECK(cl_model_get_item(&model, rx_id, &mi) == 0);
				env_add_simple(&env, fid, CL_MOVE, 0, "R1", "rx.txt", "",
					       NULL, rx_id, mi.version, 0, &fseq);
				free(mi.bytes);
			}
			if (fcnt >= 3)
				env_add_simple(&env, fid, CL_REMOVE, 0, NULL, NULL, local1, NULL, NULL, NULL, 0, &fseq);
			ol_queue_counts(env.queue, &w, &b);
			/* The removal brings one of rx.txt, whose name the file had taken over. */
			CHECK(w == (size_t)fcnt + (fcnt >= 3 ? 2U : 1U) && b == 0U);

			/* The service's fk.txt changes, so the content conflicts and forks. */
			CHECK(cl_model_update_file(&model, fid, "remote-1", 8U, 105) == 0);
			env_close(&env);

			pid = fork();
			CHECK(pid >= 0);
			if (pid == 0) {
				struct test_env cenv;

				env_open(&cenv, base, sub, &model, 1, 0);
				(void)snprintf(g_eng_stop_tag, sizeof(g_eng_stop_tag), "%s", stop_tags[ti]);
				g_eng_stop_skip = (ti == 3 && fcnt > 1) ? 1 : 0;
				env_bypass_debounce_and_send(&cenv);
				_exit(0);
			}
			CHECK(waitpid(pid, &status, 0) == pid);
			CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

			/* Reopens in parent and settles cleanly. */
			env_open(&env, base, sub, &model, 1, 0);
			for (k = 0; k < 6; k++) {
				fake_clock_advance(600000LL);
				env_bypass_debounce_and_send(&env);
			}
			ol_queue_counts(env.queue, &w, &b);
			CHECK(w == 0U && b == 0U);

			/* The service keeps its own change; ours is a second file. */
			check_model_file(&model, "R1", "fk.txt", "remote-1");
			if (fcnt <= 1) {
				CHECK(model_conflict_copies(&model) == 1U);
				CHECK(cl_model_has_bytes(&model, fcnt == 0 ? "local-0" : "local-1", 7U) == 1);
				check_model_file(&model, "R1", "rx.txt", "rx");
			} else if (fcnt == 2) {
				CHECK(model_conflict_copies(&model) == 0U);
				check_model_file(&model, "R1", "rx.txt", "local-1");
			} else {
				CHECK(model_conflict_copies(&model) == 0U);
				CHECK(cl_model_count_live(&model, "R1", "rx.txt") == 0U);
			}
			free(ver);
			env_close(&env);
			cl_model_destroy(&model);
		}
	}

	/* 11b: ENOSPC failure at step 4/5 followed by 3 save-again modes before retry. */
	{
		int mode;

		for (mode = 0; mode < 3; mode++) {
			struct cl_model model;
			struct test_env env;
			char sub[64];
			char fid[128];
			struct cl_model_item mi;
			size_t w;
			size_t b;

			(void)snprintf(sub, sizeof(sub), "g11_resave_%d", mode);
			cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
			model.now_wall = fake_wall_now;
			env_open(&env, base, sub, &model, 1, 0);
			env_sync_round(&env);

			CHECK(cl_model_put_file(&model, "R1", "rs.txt", "v0", 2U, 100, fid) == 0);
			env_sync_round(&env);
			CHECK(cl_model_get_item(&model, fid, &mi) == 0);

			env_modify_and_finish(&env, fid, mi.version, NULL, "R1", "rs.txt", "save-1", 6U, 110);
			if (mode == 2) {
				/* Mode 2: follower waiting on fid; ENOSPC on step4_discard, then new save joins follower! */
				env_modify_and_finish(&env, fid, "v_s1", NULL, "R1", "rs.txt", "save-2", 6U, 120);
			}
			CHECK(cl_model_update_file(&model, fid, "rem", 3U, 105) == 0);

			if (mode == 0) {
				/* Mode 0: fails 3x -> blocked("failing"), then new save joins blocked! */
				int k;

				for (k = 0; k < 3; k++) {
					(void)snprintf(g_eng_fail_tag, sizeof(g_eng_fail_tag), "fork_step5_fail");
					g_eng_fail_err = ENOSPC;
					fake_clock_advance(600000LL);
					env_bypass_debounce_and_send(&env);
				}
				ol_queue_counts(env.queue, &w, &b);
				CHECK(b == 1U);
				env_modify_and_finish(&env, fid, mi.version, NULL, "R1", "rs.txt", "save-after-block", 16U, 130);
			} else if (mode == 1) {
				/* Mode 1: fails twice, then new save waits behind, 3rd failure triggers U11 join! */
				int k;

				for (k = 0; k < 2; k++) {
					(void)snprintf(g_eng_fail_tag, sizeof(g_eng_fail_tag), "fork_step5_fail");
					g_eng_fail_err = ENOSPC;
					fake_clock_advance(600000LL);
					env_bypass_debounce_and_send(&env);
				}
				env_modify_and_finish(&env, fid, "v_s1", NULL, "R1", "rs.txt", "save-while-fail", 15U, 130);
				(void)snprintf(g_eng_fail_tag, sizeof(g_eng_fail_tag), "fork_step5_fail");
				g_eng_fail_err = ENOSPC;
				fake_clock_advance(600000LL);
				env_bypass_debounce_and_send(&env);
			} else {
				/* Mode 2: step4_discard fails, then new save joins waiting follower! */
				(void)snprintf(g_eng_fail_tag, sizeof(g_eng_fail_tag), "fork_step6_fail");
				g_eng_fail_err = ENOSPC;
				env_bypass_debounce_and_send(&env);
				env_modify_and_finish(&env, fid, "v_s2", NULL, "R1", "rs.txt", "save-join-follow", 16U, 130);
			}
			free(mi.bytes);

			/* A change the failures blocked is tried again by itself later. */
			fake_clock_advance(600000LL);
			env_retry_blocked(&env);
			env_bypass_debounce_and_send(&env);
			ol_queue_counts(env.queue, &w, &b);
			CHECK(w == 0U && b == 0U);
			if (mode == 0)
				CHECK(cl_model_has_bytes(&model, "save-after-block", 16U) != 0);
			else if (mode == 1)
				CHECK(cl_model_has_bytes(&model, "save-while-fail", 15U) != 0);
			else
				CHECK(cl_model_has_bytes(&model, "save-join-follow", 16U) != 0);

			env_close(&env);
			cl_model_destroy(&model);
		}
	}

	/*
	 * 11c: the fork stops after copying a follower and before discarding it;
	 * the copy is then either sent (0) or discarded by the user (1) before the
	 * fork is run again.
	 */
	{
		int gone;

		for (gone = 0; gone < 2; gone++) {
			struct cl_model model;
			struct test_env env;
			struct cl_model_fault flt;
			char sub[64];
			char fid[128];
			char rx_id[128];
			struct cl_model_item mi;
			struct ol_change qch;
			uint64_t after;
			uint64_t copy_seq;
			uint64_t seq;
			char local0[64];
			size_t w;
			size_t b;
			int k;

			(void)snprintf(sub, sizeof(sub), "g11_after_%d", gone);
			cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
			model.now_wall = fake_wall_now;
			env_open(&env, base, sub, &model, 1, 0);
			env_sync_round(&env);

			CHECK(cl_model_put_file(&model, "R1", "ak.txt", "v0", 2U, 100, fid) == 0);
			CHECK(cl_model_put_file(&model, "R1", "rx.txt", "rx", 2U, 100, rx_id) == 0);
			env_sync_round(&env);
			CHECK(cl_model_get_item(&model, fid, &mi) == 0);
			quickxor_version("local-0", 7U, local0);

			/* The content is tried once without an answer; the rest waits behind it. */
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 2;
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			cl_model_add_fault(&model, &flt);
			env_modify_and_finish(&env, fid, mi.version, NULL, "R1", "ak.txt", "local-0", 7U, 110);
			env_bypass_debounce_and_send(&env);
			cl_model_clear_faults(&model);
			free(mi.bytes);
			if (gone == 0)
				env_modify_and_finish(&env, fid, local0, NULL, "R1", "ak.txt", "local-1", 7U, 120);
			CHECK(cl_model_get_item(&model, rx_id, &mi) == 0);
			env_add_simple(&env, fid, CL_MOVE, 0, "R1", "rx.txt", "",
				       NULL, rx_id, mi.version, 0, &seq);
			free(mi.bytes);

			CHECK(cl_model_update_file(&model, fid, "ak-rem", 6U, 105) == 0);

			/* The discard of the first follower fails; a kept-back creation waits. */
			(void)snprintf(g_eng_fail_tag, sizeof(g_eng_fail_tag), "fork_step6_fail");
			g_eng_fail_err = ENOSPC;
			if (gone != 0) {
				memset(&flt, 0, sizeof(flt));
				flt.op_filter = 1;
				flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
				cl_model_add_fault(&model, &flt);
			}
			env_bypass_debounce_and_send(&env);
			cl_model_clear_faults(&model);

			if (gone != 0) {
				/* The user discards the copied rename before it is sent. */
				copy_seq = 0ULL;
				after = 0ULL;
				for (;;) {
					memset(&qch, 0, sizeof(qch));
					if (ol_queue_next(env.queue, NULL, after, &qch) != 0)
						break;
					after = qch.seq;
					if (strncmp(qch.object, "new-", 4U) == 0 && qch.op == CL_MOVE)
						copy_seq = qch.seq;
					ol_change_clear(&qch);
				}
				CHECK(copy_seq != 0ULL);
				CHECK(ol_queue_discard(env.queue, copy_seq) == 0);
				cl_account_lock(env.acct);
				cl_account_unlock(env.acct);
			}

			for (k = 0; k < 4; k++) {
				fake_clock_advance(600000LL);
				env_bypass_debounce_and_send(&env);
			}
			ol_queue_counts(env.queue, &w, &b);
			CHECK(w == 0U && b == 0U);
			check_model_file(&model, "R1", "ak.txt", "ak-rem");
			if (gone == 0) {
				check_model_file(&model, "R1", "rx.txt", "local-1");
				CHECK(model_conflict_copies(&model) == 0U);
			} else {
				check_model_file(&model, "R1", "rx.txt", "rx");
				CHECK(model_conflict_copies(&model) == 1U);
				CHECK(cl_model_has_bytes(&model, "local-0", 7U) == 1);
			}

			env_close(&env);
			cl_model_destroy(&model);
		}
	}

	/* 11d: forked_while_open (open k/w during fork, closed afterwards). */
	{
		struct cl_model model;
		struct test_env env;
		char fid[128];
		struct cl_model_item mi;
		struct cl_copy cpy;
		struct cl_ranges r;
		struct cl_write as;
		struct cl_write wr;
		struct cl_store_result sres;
		int cfd;
		int shared;
		size_t w;
		size_t b;

		cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
		model.now_wall = fake_wall_now;
		env_open(&env, base, "g11_open", &model, 1, 0);
		env_sync_round(&env);

		CHECK(cl_model_put_file(&model, "R1", "openfk.txt", "v0", 2U, 100, fid) == 0);
		env_sync_round(&env);
		CHECK(cl_model_get_item(&model, fid, &mi) == 0);

		/* First save queued, and open write started on fid before conflict resolves! */
		env_modify_and_finish(&env, fid, mi.version, NULL, "R1", "openfk.txt", "first-edit", 10U, 110);
		cfd = -1;
		memset(&cpy, 0, sizeof(cpy));
		CHECK(cl_store_new_copy(env.store, fid, mi.version, 2ULL, &cfd, &cpy) == 0);
		write_all_fd(cfd, "v0", 2U);
		(void)close(cfd);
		memset(&r, 0, sizeof(r));
		r.whole = 1U;
		CHECK(cl_store_filled(env.store, fid, cpy.file, &r,
				      "0000000000000000000000000000000000000000000000000000000000000000") == 0);
		cl_ranges_clear(&r);
		memset(&as, 0, sizeof(as));
		as.file = cpy.file;
		as.object = fid;
		as.base = mi.version;
		as.parent = "R1";
		as.name = "openfk.txt";
		as.modified = 120;
		CHECK(cl_store_modify(env.store, &as, &wr) == 0);
		cl_copy_clear(&cpy);
		free(mi.bytes);
		(void)snprintf(env.open_objs[env.open_count++], 128U, "%s", fid);

		/* Remote changes -> engine_fork splits first-edit AND moves wr to new-fork! */
		CHECK(cl_model_update_file(&model, fid, "rem-open", 8U, 105) == 0);
		env_bypass_debounce_and_send(&env);
		/* The open file follows the fork, on to the identifier it gets there. */
		CHECK(strcmp(env.open_objs[0], fid) != 0);

		/* Now closes the open write -> goes to the forked conflict object! */
		cfd = -1;
		shared = 0;
		CHECK(cl_store_open_write(env.store, wr.file, &cfd, &shared) == 0);
		CHECK(ftruncate(cfd, 0) == 0);
		write_all_fd(cfd, "while-open-body", 15U);
		(void)close(cfd);
		CHECK(cl_store_finish(env.store, wr.file, 0, NULL, &sres) == 0);
		cl_write_clear(&wr);
		env_bypass_debounce_and_send(&env);
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		check_model_file(&model, "R1", "openfk.txt", "rem-open");
		CHECK(model_conflict_copies(&model) == 1U);
		CHECK(cl_model_get_item(&model, env.open_objs[0], &mi) == 0);
		CHECK(mi.trashed == 0);
		CHECK(mi.len == 15U && memcmp(mi.bytes, "while-open-body", 15U) == 0);
		free(mi.bytes);

		env_close(&env);
		cl_model_destroy(&model);
	}
}

/*
 * Makes a creation the service accepted without answering, and then fails to
 * answer it until the queue blocks it.
 */
static void
make_unsure_and_blocked(
	struct test_env *env,
	struct cl_model *model,
	const char *object,
	const char *name,
	const char *bytes,
	int64_t modified)
{
	struct cl_model_fault flt;
	size_t w;
	size_t b;
	int k;

	memset(&flt, 0, sizeof(flt));
	flt.op_filter = 1;
	flt.kind = CL_MODEL_FAULT_CUT_AFTER;
	cl_model_add_fault(model, &flt);
	env_create_and_finish(env, object, "R1", name, bytes, strlen(bytes), modified);
	env_bypass_debounce_and_send(env);

	memset(&flt, 0, sizeof(flt));
	flt.op_filter = 1;
	flt.kind = CL_MODEL_FAULT_OUTCOME;
	flt.outcome_kind = OL_UNKNOWN;
	flt.sticky = 1;
	cl_model_add_fault(model, &flt);
	for (k = 0; k < 4; k++) {
		fake_clock_advance(600000LL);
		env_bypass_debounce_and_send(env);
	}
	ol_queue_counts(env->queue, &w, &b);
	CHECK(w == 0U && b == 1U);
	CHECK(cl_model_count_live(model, "R1", name) == 1U);
	cl_model_clear_faults(model);
}

/*
 * Test 13: two_machines.  Two engines share one service and work at random:
 * create, save, save bytes with the same quickXorHash, move a file over
 * another, rename, move, bin a folder, delete, restore on the service, sync,
 * send with lost replies and failures, disconnect, pause and die.  At the end
 * both are settled and every content a machine saved must be at the service
 * (a live file, a binned one or a version), unless the same machine replaced
 * or removed it before it was sent.  Both trees must show the service's tree.
 * With one writing machine there is no conflict copy beyond what lost replies
 * explain, and nothing is restored at the service: that is a change of its own.
 */

#define TWO_CONTENT_BYTES	200U
#define TWO_CONTENTS_MAX	600U
#define TWO_VIEW_MAX		96U
#define TWO_FILES_MAX		14U
#define TWO_LAST_MAX		256U

/* One content the machines saved; each is a different run of bytes. */
struct two_content {
	uint8_t bytes[TWO_CONTENT_BYTES];
	char version[80];
	int excused;			/* replaced or removed by its own machine before it was sent */
	int machine;
};

/* The content a machine last saved under an object. */
struct two_last {
	char object[128];
	int content;
};

/* One machine: an engine and what the test remembers about its user. */
struct two_machine {
	struct test_env env;
	char sub[64];
	int offline;
	int paused;
	struct two_last last[TWO_LAST_MAX];
	size_t last_count;
};

/* One thing a machine's tree shows. */
struct two_seen {
	char object[128];
	char parent[128];
	char name[256];
	char version[80];
	unsigned kind;
	unsigned waiting;
};

/* A whole random run. */
struct two_world {
	struct cl_model model;
	struct two_machine machine[2];
	struct two_content *content;
	size_t content_count;
	uint64_t random;
	unsigned seed;
	unsigned step;
	int writers;			/* 1: only machine 0 changes anything */
	int calm;			/* no call fails but for the network being away */
	unsigned lost;			/* replies lost and forks stopped: what may leave a second copy */
	unsigned serial;
	unsigned marks_dropped;		/* the sync waits hours after the fourth in a day */
	int64_t clock;
};

/* What the runs did, for the line printed at the end. */
struct two_totals {
	size_t contents;
	size_t excused;
	unsigned copies;
	unsigned strict;		/* seeds in which no conflict copy was allowed and none appeared */
};

static struct two_world *g_two;
static const char *g_two_base;

/* Draws the next number below limit. */
static unsigned
two_random(
	struct two_world *w,
	unsigned limit)
{
	w->random ^= w->random << 13;
	w->random ^= w->random >> 7;
	w->random ^= w->random << 17;
	return (unsigned)((w->random >> 11) % limit);
}

/* Fails with the seed and the step that found it. */
static void
two_fail(
	const struct two_world *w,
	const char *what)
{
	fprintf(stderr, "two_machines: seed %u step %u writers %d: %s\n",
		w->seed, w->step, w->writers, what);
	exit(1);
}

/* Follows an object that became another to what each machine remembers of it. */
static void
two_moved(
	void *context,
	const char *from,
	const char *to)
{
	struct two_machine *m;
	size_t i;
	size_t at;

	if (g_two == NULL)
		return;
	m = (context == (void *)&g_two->machine[0].env) ? &g_two->machine[0] : &g_two->machine[1];
	for (i = 0U; i < m->last_count; i++) {
		if (strcmp(m->last[i].object, from) != 0)
			continue;
		for (at = 0U; at < m->last_count; at++) {
			if (at != i && strcmp(m->last[at].object, to) == 0)
				m->last[at].object[0] = '\0';
		}
		(void)snprintf(m->last[i].object, sizeof(m->last[i].object), "%s", to);
	}
}

/* Finds what a machine remembers of an object, adding it when asked. */
static struct two_last *
two_last_of(
	struct two_machine *m,
	const char *object,
	int add)
{
	size_t i;

	for (i = 0U; i < m->last_count; i++) {
		if (strcmp(m->last[i].object, object) == 0)
			return &m->last[i];
	}
	if (add == 0)
		return NULL;
	CHECK(m->last_count < TWO_LAST_MAX);
	(void)snprintf(m->last[m->last_count].object, sizeof(m->last[0].object), "%s", object);
	m->last[m->last_count].content = -1;
	return &m->last[m->last_count++];
}

/* The user of m replaced or removed object: what it held and never sent is let go. */
static void
two_supersede(
	struct two_world *w,
	struct two_machine *m,
	const char *object)
{
	struct two_last *last;
	struct two_content *c;

	last = two_last_of(m, object, 0);
	if (last == NULL || last->content < 0)
		return;
	c = &w->content[last->content];
	if (cl_model_has_bytes(&w->model, c->bytes, TWO_CONTENT_BYTES) == 0)
		c->excused = 1;
	last->content = -1;
}

/* Records a content's version under the hash the service uses. */
static void
two_version_of(
	const struct two_world *w,
	struct two_content *c)
{
	static const char hex[] = "0123456789abcdef";
	unsigned char digest[32];
	unsigned length;
	size_t i;

	if (w->model.hash_mode == 'q') {
		quickxor_version(c->bytes, TWO_CONTENT_BYTES, c->version);
		return;
	}
	length = 0U;
	CHECK(EVP_Digest(c->bytes, TWO_CONTENT_BYTES, digest, &length, EVP_sha256(), NULL) == 1);
	c->version[0] = 's';
	c->version[1] = ':';
	for (i = 0U; i < 32U; i++) {
		c->version[2U + i * 2U] = hex[digest[i] >> 4];
		c->version[3U + i * 2U] = hex[digest[i] & 0x0fU];
	}
	c->version[66] = '\0';
}

/* Makes bytes no other content has. */
static int
two_new_content(
	struct two_world *w,
	int machine)
{
	struct two_content *c;
	uint64_t mix;
	size_t i;

	CHECK(w->content_count < TWO_CONTENTS_MAX);
	c = &w->content[w->content_count];
	memset(c, 0, sizeof(*c));
	c->machine = machine;
	mix = ((uint64_t)w->seed << 32) ^ (uint64_t)(w->content_count + 1U) * 0x9e3779b97f4a7c15ULL;
	for (i = 0U; i < TWO_CONTENT_BYTES; i++) {
		mix ^= mix << 13;
		mix ^= mix >> 7;
		mix ^= mix << 17;
		c->bytes[i] = (uint8_t)(mix >> 24);
	}
	(void)snprintf((char *)c->bytes, 16U, "c%u", (unsigned)w->content_count);
	two_version_of(w, c);
	return (int)w->content_count++;
}

/* Makes other bytes with the same quickXorHash as old: two bytes 160 apart trade places. */
static int
two_twin_content(
	struct two_world *w,
	int machine,
	int old)
{
	struct two_content *c;
	uint8_t swap;
	size_t at;
	unsigned tries;

	CHECK(w->content_count < TWO_CONTENTS_MAX);
	c = &w->content[w->content_count];
	*c = w->content[old];
	c->excused = 0;
	c->machine = machine;
	at = 16U;
	for (tries = 0U; tries < 64U; tries++) {
		at = 16U + two_random(w, TWO_CONTENT_BYTES - 16U - 160U);
		if (c->bytes[at] != c->bytes[at + 160U])
			break;
	}
	swap = c->bytes[at];
	c->bytes[at] = c->bytes[at + 160U];
	c->bytes[at + 160U] = swap;
	if (cl_model_has_bytes(&w->model, c->bytes, TWO_CONTENT_BYTES) != 0)
		return two_new_content(w, machine);
	two_version_of(w, c);
	return (int)w->content_count++;
}

/* Walks a machine's tree from the top. */
static size_t
two_view(
	struct two_machine *m,
	struct two_seen *view)
{
	size_t count;
	size_t next;
	size_t at;
	struct cl_seen seen;
	const char *folder;

	cl_account_lock(m->env.acct);
	count = 0U;
	next = 0U;
	folder = "R1";
	for (;;) {
		at = 0U;
		while (cl_tree_each(m->env.acct->tree, folder, &at, &seen) == 0) {
			CHECK(count < TWO_VIEW_MAX);
			(void)snprintf(view[count].object, sizeof(view[0].object), "%s", seen.object);
			(void)snprintf(view[count].parent, sizeof(view[0].parent), "%s", folder);
			(void)snprintf(view[count].name, sizeof(view[0].name), "%s", seen.name);
			(void)snprintf(view[count].version, sizeof(view[0].version), "%s",
				       seen.version != NULL ? seen.version : "");
			view[count].kind = seen.kind;
			view[count].waiting = seen.waiting;
			count++;
		}
		while (next < count && view[next].kind != (unsigned)CL_FOLDER)
			next++;
		if (next >= count)
			break;
		folder = view[next].object;
		next++;
	}
	cl_account_unlock(m->env.acct);
	return count;
}

/* Picks one entry of a kind; -1: none. */
static int
two_pick(
	struct two_world *w,
	const struct two_seen *view,
	size_t count,
	int kind)
{
	int found[TWO_VIEW_MAX];
	size_t total;
	size_t i;

	total = 0U;
	for (i = 0U; i < count; i++) {
		if (kind < 0 || view[i].kind == (unsigned)kind)
			found[total++] = (int)i;
	}
	if (total == 0U)
		return -1;
	return found[two_random(w, (unsigned)total)];
}

/* 1: the folder shows the name. */
static int
two_name_used(
	const struct two_seen *view,
	size_t count,
	const char *folder,
	const char *name)
{
	size_t i;

	for (i = 0U; i < count; i++) {
		if (strcmp(view[i].parent, folder) == 0 && strcmp(view[i].name, name) == 0)
			return 1;
	}
	return 0;
}

/* 1: entry is folder or lies under it. */
static int
two_under(
	const struct two_seen *view,
	size_t count,
	const char *entry,
	const char *folder)
{
	char at[128];
	size_t i;
	unsigned depth;

	(void)snprintf(at, sizeof(at), "%s", entry);
	for (depth = 0U; depth < 32U; depth++) {
		if (strcmp(at, folder) == 0)
			return 1;
		for (i = 0U; i < count; i++) {
			if (strcmp(view[i].object, at) == 0)
				break;
		}
		if (i == count)
			return 0;
		(void)snprintf(at, sizeof(at), "%s", view[i].parent);
	}
	return 0;
}

/* Saves content over a file the machine shows, as the mount does after it has the bytes. */
static void
two_save(
	struct two_world *w,
	struct two_machine *m,
	const struct two_seen *file,
	int content)
{
	struct cl_copy copy;
	struct two_last *last;

	two_supersede(w, m, file->object);
	memset(&copy, 0, sizeof(copy));
	if (cl_store_copy(m->env.store, file->object, &copy) == 0) {
		if (copy.version == NULL || strcmp(copy.version, file->version) != 0)
			(void)cl_store_forget(m->env.store, file->object, copy.file);
		cl_copy_clear(&copy);
	}
	last = two_last_of(m, file->object, 1);
	last->content = content;
	env_modify_and_finish(&m->env, file->object, file->version, NULL, file->parent, file->name,
			      w->content[content].bytes, TWO_CONTENT_BYTES, ++w->clock);
}

/* Finds the queued creation of a new object. */
static int
two_queued_make(
	struct two_machine *m,
	const char *object,
	struct ol_change *out)
{
	uint64_t after;

	after = 0ULL;
	for (;;) {
		memset(out, 0, sizeof(*out));
		if (ol_queue_next(m->env.queue, NULL, after, out) != 0)
			return 0;
		after = out->seq;
		if (out->op == CL_MAKE && out->object != NULL && strcmp(out->object, object) == 0)
			return 1;
		ol_change_clear(out);
	}
}

/* Stops making a thing that is not at the service yet, or queues its removal. */
static void
two_give_up_make(
	struct two_machine *m,
	const struct two_seen *entry)
{
	struct ol_change make;
	uint64_t seq;
	int done;

	done = 0;
	if (two_queued_make(m, entry->object, &make) != 0) {
		if ((make.tried == 0 || make.unsure == 0) &&
		    ol_queue_discard(m->env.queue, make.seq) == 0)
			done = 1;
		ol_change_clear(&make);
	}
	if (done == 0)
		env_add_simple(&m->env, entry->object, CL_REMOVE, entry->kind == (unsigned)CL_FOLDER,
			       NULL, NULL, entry->version, NULL, NULL, NULL,
			       entry->kind == (unsigned)CL_FOLDER, &seq);
	cl_account_lock(m->env.acct);
	cl_account_unlock(m->env.acct);
}

/* The version of the service's item the machine last heard of. */
static int
two_item_version(
	struct two_machine *m,
	const char *id,
	char out[80])
{
	char key[OL_DB_KEY_MAX + 1U];
	struct cl_item item;
	void *raw;
	size_t length;
	int gone;

	out[0] = '\0';
	CHECK(ol_key(key, sizeof(key), "drive", id) == 0);
	raw = NULL;
	length = 0U;
	gone = 0;
	if (ol_item_get(m->env.db, key, &raw, &length, &gone) != 0)
		return ENOENT;
	memset(&item, 0, sizeof(item));
	if (gone != 0 || cl_item_read(raw, length, &item) != 0) {
		free(raw);
		return ENOENT;
	}
	(void)snprintf(out, 80U, "%s", item.version != NULL ? item.version : "");
	cl_item_clear(&item);
	free(raw);
	return 0;
}

/* Moves source over target, both files, as the mount's rename over does. */
static void
two_move_over(
	struct two_world *w,
	struct two_machine *m,
	const struct two_seen *source,
	const struct two_seen *target)
{
	char target_version[80];
	char sent_versions[CL_SENT_MAX][80];
	unsigned sent_count;
	const struct cl_change *waiting;
	size_t at;
	struct ol_change change;
	struct ol_change make;
	struct cl_edit edit;
	uint64_t after;
	uint64_t seq;
	size_t i;
	int drop_make;

	/* The user writes over the target: what it held and never sent is let go. */
	if (strncmp(source->object, "new-", 4U) == 0)
		return;
	two_supersede(w, m, target->object);

	if (strncmp(target->object, "new-", 4U) == 0) {
		drop_make = 0;
		if (two_queued_make(m, target->object, &make) != 0) {
			drop_make = (make.tried == 0 || make.unsure == 0) ? 1 : 0;
			seq = make.seq;
			ol_change_clear(&make);
		}
		env_add_simple(&m->env, source->object, CL_MOVE, 0, target->parent, target->name, "",
			       NULL, drop_make != 0 ? NULL : target->object,
			       drop_make != 0 ? NULL : target->version, 0, &after);
		if (drop_make != 0)
			CHECK(ol_queue_discard(m->env.queue, seq) == 0);
		cl_account_lock(m->env.acct);
		cl_account_unlock(m->env.acct);
		return;
	}

	if (two_item_version(m, target->object, target_version) != 0)
		return;

	cl_account_lock(m->env.acct);

	/* The target's waiting contents, under its old name too, are what an earlier try may have left. */
	sent_count = 0U;
	at = 0U;
	while (cl_order_of(m->env.acct->order, target->object, &at, &waiting) == 0) {
		if (waiting->edit->version != NULL && sent_count < CL_SENT_MAX)
			(void)snprintf(sent_versions[sent_count++], 80U, "%s", waiting->edit->version);
		for (i = 0U; i < waiting->edit->sent_count; i++) {
			if (waiting->edit->sent[i].version != NULL && sent_count < CL_SENT_MAX)
				(void)snprintf(sent_versions[sent_count++], 80U, "%s", waiting->edit->sent[i].version);
		}
	}

	memset(&change, 0, sizeof(change));
	change.object = (char *)source->object;
	change.base = "";
	memset(&edit, 0, sizeof(edit));
	edit.op = CL_MOVE;
	edit.parent = (char *)target->parent;
	edit.name = (char *)target->name;
	edit.replaces = (char *)target->object;
	edit.replaces_version = target_version;
	edit.modified = -1;
	for (i = 0U; i < sent_count; i++)
		edit.sent[i].version = sent_versions[i];
	edit.sent_count = sent_count;
	CHECK(cl_engine_add(m->env.acct, &change, &edit, &seq) == 0);
	cl_account_unlock(m->env.acct);
}

/* One change the machine's user makes to the files. */
static void
two_user(
	struct two_world *w,
	int which)
{
	static const char *const names[6] = { "a.txt", "b.txt", "c.txt", "d.txt", "e", "f" };
	struct two_machine *m;
	struct two_seen view[TWO_VIEW_MAX];
	size_t count;
	size_t files;
	size_t i;
	const char *name;
	const char *folder;
	char object[64];
	uint64_t seq;
	unsigned what;
	int pick;
	int other;
	int content;

	m = &w->machine[which];
	count = two_view(m, view);
	files = 0U;
	for (i = 0U; i < count; i++) {
		if (view[i].kind == (unsigned)CL_FILE)
			files++;
	}
	name = names[two_random(w, 6U)];
	pick = two_pick(w, view, count, CL_FOLDER);
	folder = (pick >= 0 && two_random(w, 2U) != 0U) ? view[pick].object : "R1";

	what = two_random(w, 20U);
	if (what < 3U) {
		/* A new file. */
		struct two_last *last;

		if (files >= TWO_FILES_MAX || two_name_used(view, count, folder, name) != 0)
			return;
		(void)snprintf(object, sizeof(object), "new-%u-%u-%u", w->seed, (unsigned)which, ++w->serial);
		content = two_new_content(w, which);
		last = two_last_of(m, object, 1);
		last->content = content;
		env_create_and_finish(&m->env, object, folder, name,
				      w->content[content].bytes, TWO_CONTENT_BYTES, ++w->clock);
	} else if (what == 3U) {
		/* A new folder. */
		if (count >= TWO_VIEW_MAX / 3U || two_name_used(view, count, folder, name) != 0)
			return;
		(void)snprintf(object, sizeof(object), "new-d%u-%u-%u", w->seed, (unsigned)which, ++w->serial);
		env_add_simple(&m->env, object, CL_MAKE, 1, folder, name, NULL, "", NULL, NULL, 0, &seq);
	} else if (what < 10U) {
		/* A save: other bytes, or other bytes with the same quickXorHash. */
		pick = two_pick(w, view, count, CL_FILE);
		if (pick < 0)
			return;
		content = -1;
		if (what >= 8U) {
			for (i = 0U; i < w->content_count; i++) {
				if (strcmp(w->content[i].version, view[pick].version) == 0) {
					content = two_twin_content(w, which, (int)i);
					break;
				}
			}
		}
		if (content < 0)
			content = two_new_content(w, which);
		two_save(w, m, &view[pick], content);
	} else if (what < 12U) {
		/* A removal of a file. */
		pick = two_pick(w, view, count, CL_FILE);
		if (pick < 0)
			return;
		two_supersede(w, m, view[pick].object);
		if (strncmp(view[pick].object, "new-", 4U) == 0) {
			two_give_up_make(m, &view[pick]);
		} else {
			env_add_simple(&m->env, view[pick].object, CL_REMOVE, 0, NULL, NULL,
				       view[pick].version, NULL, NULL, NULL, 0, &seq);
		}
	} else if (what == 12U) {
		/* A folder put into the trash with all in it, refused when anything waits. */
		pick = two_pick(w, view, count, CL_FOLDER);
		if (pick < 0 || view[pick].waiting != 0U || strncmp(view[pick].object, "new-", 4U) == 0)
			return;
		for (i = 0U; i < count; i++) {
			if (view[i].waiting != 0U && two_under(view, count, view[i].object, view[pick].object) != 0)
				return;
		}
		env_add_simple(&m->env, view[pick].object, CL_REMOVE, 1, NULL, NULL, "",
			       NULL, NULL, NULL, 1, &seq);
	} else if (what < 15U) {
		/* A rename. */
		pick = two_pick(w, view, count, -1);
		if (pick < 0 || two_name_used(view, count, view[pick].parent, name) != 0)
			return;
		env_add_simple(&m->env, view[pick].object, CL_MOVE, view[pick].kind == (unsigned)CL_FOLDER,
			       view[pick].parent, name, "", NULL, NULL, NULL, 0, &seq);
	} else if (what < 17U) {
		/* A move to another folder. */
		pick = two_pick(w, view, count, -1);
		if (pick < 0 || strcmp(view[pick].parent, folder) == 0 ||
		    two_under(view, count, folder, view[pick].object) != 0 ||
		    two_name_used(view, count, folder, view[pick].name) != 0)
			return;
		env_add_simple(&m->env, view[pick].object, CL_MOVE, view[pick].kind == (unsigned)CL_FOLDER,
			       folder, view[pick].name, "", NULL, NULL, NULL, 0, &seq);
	} else {
		/* A file moved over another. */
		pick = two_pick(w, view, count, CL_FILE);
		other = two_pick(w, view, count, CL_FILE);
		if (pick < 0 || other < 0 || pick == other)
			return;
		two_move_over(w, m, &view[pick], &view[other]);
	}
}

/* One round of the service's changes into a machine, which may fail; 1: all read. */
static int
two_round(
	struct two_machine *m)
{
	struct ol_outcome outcome;
	int again;
	int done;

	do {
		memset(&outcome, 0, sizeof(outcome));
		again = 0;
		(void)cl_engine_round(m->env.acct, NULL, &again, &outcome);
		done = outcome.kind == OL_DONE ? 1 : 0;
		if (done == 0)
			again = 0;
		ol_outcome_clear(&outcome);
	} while (again != 0);
	return done;
}

/* Lets the service fail a machine's calls the way the draw says. */
static void
two_faults(
	struct two_world *w,
	const struct two_machine *m)
{
	struct cl_model_fault flt;
	unsigned draw;

	memset(&flt, 0, sizeof(flt));
	if (m->offline != 0) {
		flt.kind = CL_MODEL_FAULT_OUTCOME;
		flt.outcome_kind = OL_OFFLINE;
		flt.sticky = 1;
		cl_model_add_fault(&w->model, &flt);
		return;
	}
	if (w->calm != 0)
		return;
	draw = two_random(w, 100U);
	if (draw < 14U) {
		flt.kind = (draw < 8U) ? CL_MODEL_FAULT_CUT_AFTER : CL_MODEL_FAULT_CUT_BEFORE;
		flt.op_filter = 1 + (int)two_random(w, 4U);
		if (flt.kind == CL_MODEL_FAULT_CUT_AFTER)
			w->lost++;
		cl_model_add_fault(&w->model, &flt);
	} else if (draw < 20U) {
		flt.kind = CL_MODEL_FAULT_OUTCOME;
		flt.outcome_kind = (draw < 17U) ? OL_FAILED : OL_UNKNOWN;
		flt.op_filter = 1 + (int)two_random(w, 7U);
		cl_model_add_fault(&w->model, &flt);
	}
}

/* Sends what a machine has waiting. */
static void
two_send(
	struct two_world *w,
	struct two_machine *m)
{
	static const char *const stops[4] = {
		"fork_step2_fail", "fork_step3_fail", "fork_step6_fail", "fork_step5_fail"
	};

	two_faults(w, m);
	if (two_random(w, 8U) == 0U)
		ol_queue_wake(m->env.queue);
	if (w->calm == 0 && two_random(w, 20U) == 0U) {
		(void)snprintf(g_eng_fail_tag, sizeof(g_eng_fail_tag), "%s", stops[two_random(w, 4U)]);
		g_eng_fail_err = ENOSPC;
		w->lost++;
	}
	if (two_random(w, 6U) == 0U)
		env_retry_blocked(&m->env);
	env_bypass_debounce_and_send(&m->env);
	g_eng_fail_tag[0] = '\0';
	cl_model_clear_faults(&w->model);
}

/* Puts a binned item of the service back, as a user does there. */
static void
two_restore(
	struct two_world *w)
{
	size_t i;
	size_t start;

	if (w->model.item_count == 0U)
		return;
	start = two_random(w, (unsigned)w->model.item_count);
	for (i = 0U; i < w->model.item_count; i++) {
		struct cl_model_item *it;

		it = &w->model.items[(start + i) % w->model.item_count];
		if (it->used != 0 && it->trashed != 0) {
			(void)cl_model_restore(&w->model, it->id);
			return;
		}
	}
}

/* A machine dies and is started again. */
static void
two_restart(
	struct two_world *w,
	int which)
{
	struct two_machine *m;

	m = &w->machine[which];
	env_close(&m->env);
	env_open(&m->env, g_two_base, m->sub, &w->model, 1, 0);
}

/* The user takes a change out of a folder that is gone by moving it to the top. */
static unsigned
two_answer_gone(
	struct two_world *w,
	struct two_machine *m)
{
	struct ol_change change;
	uint64_t after;
	uint64_t seq;
	char object[128];
	char name[64];
	unsigned answered;
	int folder;

	answered = 0U;
	after = 0ULL;
	for (;;) {
		memset(&change, 0, sizeof(change));
		if (ol_queue_next(m->env.queue, NULL, after, &change) != 0)
			break;
		after = change.seq;
		if (change.state != OL_CHANGE_BLOCKED || strcmp(change.error, "gone") != 0) {
			ol_change_clear(&change);
			continue;
		}
		if (cl_account_decode_item_key(change.object, object, sizeof(object)) != 0)
			(void)snprintf(object, sizeof(object), "%s", change.object);
		folder = 0;
		if (change.op == CL_MAKE)
			folder = strncmp(change.object, "new-d", 5U) == 0 ? 1 : 0;
		(void)snprintf(name, sizeof(name), "kept-%u", ++w->serial);
		ol_change_clear(&change);
		env_add_simple(&m->env, object, CL_MOVE, folder, "R1", name, "",
			       NULL, NULL, NULL, 0, &seq);
		answered++;
	}
	return answered;
}

/* Brings both machines back and lets them finish. */
static void
two_settle(
	struct two_world *w)
{
	size_t waiting[2];
	size_t blocked[2];
	unsigned round;
	unsigned quiet;
	int k;

	cl_model_clear_faults(&w->model);
	g_eng_fail_tag[0] = '\0';
	quiet = 0U;
	for (round = 0U; round < 60U && quiet < 2U; round++) {
		for (k = 0; k < 2; k++) {
			/* The network is back: what waited for it goes at once. */
			ol_queue_wake(w->machine[k].env.queue);
			env_retry_blocked(&w->machine[k].env);
			fake_clock_advance(600000LL);
			env_bypass_debounce_and_send(&w->machine[k].env);
			(void)two_round(&w->machine[k]);
		}
		for (k = 0; k < 2; k++)
			ol_queue_counts(w->machine[k].env.queue, &waiting[k], &blocked[k]);
		if (waiting[0] + waiting[1] + blocked[0] + blocked[1] == 0U) {
			quiet++;
			continue;
		}
		quiet = 0U;
		if (round % 4U == 3U) {
			for (k = 0; k < 2; k++)
				(void)two_answer_gone(w, &w->machine[k]);
		}
	}
	if (quiet < 2U) {
		for (k = 0; k < 2; k++) {
			struct ol_change change;
			uint64_t after;

			after = 0ULL;
			while (memset(&change, 0, sizeof(change)),
			       ol_queue_next(w->machine[k].env.queue, NULL, after, &change) == 0) {
				after = change.seq;
				fprintf(stderr, "machine %d: seq %llu object %s op %u state %d error %s\n",
					k, (unsigned long long)change.seq, change.object, change.op,
					change.state, change.error);
				ol_change_clear(&change);
			}
		}
		two_fail(w, "changes still wait or are stuck after settling");
	}
}

/* 1: the item and every folder above it are live. */
static int
two_live(
	const struct two_world *w,
	const struct cl_model_item *item)
{
	const char *parent;
	unsigned depth;
	size_t i;

	if (item->used == 0 || item->trashed != 0)
		return 0;
	parent = item->parent;
	for (depth = 0U; depth < 64U; depth++) {
		if (strcmp(parent, "R1") == 0)
			return 1;
		for (i = 0U; i < w->model.item_count; i++) {
			if (strcmp(w->model.items[i].id, parent) == 0)
				break;
		}
		if (i == w->model.item_count || w->model.items[i].used == 0 || w->model.items[i].trashed != 0)
			return 0;
		parent = w->model.items[i].parent;
	}
	return 0;
}

/* Checks that a machine's tree is the service's, that nothing was lost and nothing doubled. */
static void
two_check(
	struct two_world *w,
	struct two_totals *totals)
{
	struct two_seen view[TWO_VIEW_MAX];
	size_t count;
	size_t live;
	size_t i;
	size_t j;
	size_t doubled;
	size_t copies;
	int k;

	for (k = 0; k < 2; k++) {
		if (two_round(&w->machine[k]) == 0)
			two_fail(w, "a machine cannot read the service's changes after settling");
		count = two_view(&w->machine[k], view);
		live = 0U;
		for (i = 0U; i < w->model.item_count; i++) {
			const struct cl_model_item *item;

			item = &w->model.items[i];
			if (two_live(w, item) == 0)
				continue;
			live++;
			for (j = 0U; j < count; j++) {
				if (strcmp(view[j].object, item->id) == 0)
					break;
			}
			if (j == count) {
				fprintf(stderr, "machine %d misses %s %s\n", k, item->id, item->name);
				two_fail(w, "a tree misses a thing the service has");
			}
			if (strcmp(view[j].parent, item->parent) != 0 || view[j].kind != item->kind ||
			    (w->model.allow_same_name == 0 && strcmp(view[j].name, item->name) != 0) ||
			    (item->kind == (unsigned)CL_FILE && strcmp(view[j].version, item->version) != 0)) {
				fprintf(stderr, "machine %d shows %s as %s %s, the service %s %s\n", k,
					item->id, view[j].parent, view[j].name, item->parent, item->name);
				two_fail(w, "a tree shows a thing otherwise than the service");
			}
		}
		if (live != count) {
			for (j = 0U; j < count; j++)
				fprintf(stderr, "machine %d shows %s %s in %s\n", k,
					view[j].object, view[j].name, view[j].parent);
			two_fail(w, "a tree shows a thing the service does not have");
		}
	}

	for (i = 0U; i < w->content_count; i++) {
		if (w->content[i].excused != 0)
			continue;
		if (cl_model_has_bytes(&w->model, w->content[i].bytes, TWO_CONTENT_BYTES) == 0) {
			fprintf(stderr, "content c%zu of machine %d is nowhere\n", i, w->content[i].machine);
			two_fail(w, "a saved content is lost");
		}
	}

	doubled = 0U;
	copies = 0U;
	for (i = 0U; i < w->model.item_count; i++) {
		const struct cl_model_item *item;

		item = &w->model.items[i];
		if (two_live(w, item) == 0)
			continue;
		if (strstr(item->name, " (Conflict ") != NULL)
			copies++;
		if (item->kind != (unsigned)CL_FILE || item->len == 0U)
			continue;
		for (j = 0U; j < i; j++) {
			const struct cl_model_item *first;

			first = &w->model.items[j];
			if (two_live(w, first) != 0 && first->kind == (unsigned)CL_FILE &&
			    first->len == item->len && memcmp(first->bytes, item->bytes, item->len) == 0) {
				doubled++;
				break;
			}
		}
	}
	if (doubled > w->lost)
		two_fail(w, "more second copies than lost replies can explain");
	/*
	 * With one writing machine only a lost reply or a stopped fork, followed
	 * by work on what it left, may explain a conflict copy.
	 */
	if (w->writers == 1 && copies > w->lost)
		two_fail(w, "a conflict copy where only one machine changed anything");
	for (i = 0U; i < w->content_count; i++) {
		if (w->content[i].excused != 0)
			totals->excused++;
	}
	totals->contents += w->content_count;
	totals->copies += (unsigned)copies;
	if (w->writers == 1 && w->lost == 0U)
		totals->strict++;
}

/* Runs one seed. */
static void
two_run(
	const char *base,
	unsigned seed,
	unsigned steps,
	struct two_totals *totals)
{
	struct two_world *w;
	char hash;
	int k;

	w = calloc(1U, sizeof(*w));
	CHECK(w != NULL);
	w->content = calloc(TWO_CONTENTS_MAX, sizeof(*w->content));
	CHECK(w->content != NULL);
	w->seed = seed;
	w->random = 0x2545f4914f6cdd1dULL * (uint64_t)(seed + 1U);
	w->writers = (seed % 4U < 2U) ? 2 : 1;
	w->calm = (seed % 8U >= 6U) ? 1 : 0;
	w->clock = 1000;
	hash = (seed % 2U == 0U) ? 'q' : 's';
	g_store_sha_versions = (hash == 's') ? 1 : 0;
	cl_model_init(&w->model, hash, hash == 'q' ? 1 : 0, hash == 'q' ? 0 : 1,
		      hash == 'q' ? CL_NAMES_ONEDRIVE : CL_NAMES_ANY);
	w->model.now_wall = fake_wall_now;
	w->model.advance_clock = fake_clock_advance;
	g_two = w;
	g_two_base = base;
	g_moved_extra = two_moved;
	for (k = 0; k < 2; k++) {
		(void)snprintf(w->machine[k].sub, sizeof(w->machine[k].sub), "two_%u_%d", seed, k);
		env_open(&w->machine[k].env, base, w->machine[k].sub, &w->model, 1, 0);
		env_sync_round(&w->machine[k].env);
	}

	for (w->step = 0U; w->step < steps && w->content_count + 2U < TWO_CONTENTS_MAX; w->step++) {
		struct two_machine *m;
		unsigned what;

		k = (int)two_random(w, 2U);
		m = &w->machine[k];
		what = two_random(w, 100U);
		if (what < 45U) {
			if (k < w->writers)
				two_user(w, k);
		} else if (what < 66U) {
			if (m->paused == 0)
				two_send(w, m);
		} else if (what < 85U) {
			if (m->paused == 0) {
				two_faults(w, m);
				(void)two_round(m);
				cl_model_clear_faults(&w->model);
			}
		} else if (what < 89U) {
			m->offline = m->offline == 0 ? 1 : 0;
			if (m->offline == 0)
				ol_queue_wake(m->env.queue);
		} else if (what < 92U) {
			m->paused = m->paused == 0 ? 1 : 0;
		} else if (what < 95U) {
			two_restart(w, k);
		} else if (what < 98U) {
			/*
			 * A restore is a change made at the service: with one
			 * writing machine it would make a conflict copy a right one.
			 */
			if (w->writers == 2)
				two_restore(w);
		} else {
			fake_clock_advance(3600000LL);
			if (two_random(w, 4U) == 0U && w->marks_dropped < 3U) {
				w->marks_dropped++;
				cl_model_invalidate_marks(&w->model);
			}
		}
	}
	for (k = 0; k < 2; k++) {
		w->machine[k].offline = 0;
		w->machine[k].paused = 0;
	}
	two_settle(w);
	two_check(w, totals);

	for (k = 0; k < 2; k++)
		env_close(&w->machine[k].env);
	g_moved_extra = NULL;
	g_two = NULL;
	g_store_sha_versions = 0;
	cl_model_destroy(&w->model);
	free(w->content);
	free(w);
}

static void
test_group13_two_machines(const char *base)
{
	const char *text;
	unsigned seeds;
	unsigned first;
	unsigned steps;
	unsigned seed;
	struct two_totals totals;

	text = getenv("CLOUD_TWO_SEEDS");
	seeds = text != NULL ? (unsigned)strtoul(text, NULL, 10) : 40U;
	text = getenv("CLOUD_TWO_FIRST");
	first = text != NULL ? (unsigned)strtoul(text, NULL, 10) : 0U;
	text = getenv("CLOUD_TWO_STEPS");
	steps = text != NULL ? (unsigned)strtoul(text, NULL, 10) : 200U;

	g_skip_fsync = 1;
	memset(&totals, 0, sizeof(totals));
	for (seed = first; seed < first + seeds; seed++)
		two_run(base, seed, steps, &totals);
	g_skip_fsync = 0;
	printf("two_machines: %u seeds of %u steps, %zu contents (%zu let go by their user), %u conflict copies, "
	       "%u seeds allowed no copy\n",
	       seeds, steps, totals.contents, totals.excused, totals.copies, totals.strict);
}

/*
 * Test 12: made_but_unsure_then_removed (cut_after -> blocked/waiting ->
 * remove / replaces -> recreate same/diff content without conflict).
 */
static void
test_group12_made_unsure_removed(const char *base)
{
	struct cl_model model;
	struct test_env env;
	struct cl_model_item mi;
	char fid[128];
	char ver[64];
	uint64_t seq;
	size_t w;
	size_t b;

	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	env_open(&env, base, "g12", &model, 1, 0);
	env_sync_round(&env);

	/* 12a: the service accepted the creation, the queue gave up on it, the user removes it. */
	make_unsure_and_blocked(&env, &model, "new-mu1", "unsure_rm.txt", "mu1", 100);
	quickxor_version("mu1", 3U, ver);
	env_add_simple(&env, "new-mu1", CL_REMOVE, 0, NULL, NULL, ver, NULL, NULL, NULL, 0, &seq);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 0U && b == 0U);
	CHECK(cl_model_count_live(&model, "R1", "unsure_rm.txt") == 0U);
	env_sync_round(&env);
	CHECK(cl_model_count_live(&model, "R1", "unsure_rm.txt") == 0U);

	/* Recreating the name with other bytes keeps the name, with no conflict copy. */
	env_create_and_finish(&env, "new-mu2", "R1", "unsure_rm.txt", "mu2-diff", 8U, 200);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 0U && b == 0U);
	check_model_file(&model, "R1", "unsure_rm.txt", "mu2-diff");
	CHECK(model_conflict_copies(&model) == 0U);

	/* So does recreating it with the same bytes. */
	make_unsure_and_blocked(&env, &model, "new-mu4", "unsure_same.txt", "mu4", 260);
	quickxor_version("mu4", 3U, ver);
	env_add_simple(&env, "new-mu4", CL_REMOVE, 0, NULL, NULL, ver, NULL, NULL, NULL, 0, &seq);
	env_create_and_finish(&env, "new-mu5", "R1", "unsure_same.txt", "mu4", 3U, 260);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 0U && b == 0U);
	check_model_file(&model, "R1", "unsure_same.txt", "mu4");
	CHECK(model_conflict_copies(&model) == 0U);

	/* 12b: the same, but a file of the service is moved over the blocked creation. */
	CHECK(cl_model_put_file(&model, "R1", "rep_holder.txt", "from-service", 12U, 250, fid) == 0);
	env_sync_round(&env);
	make_unsure_and_blocked(&env, &model, "new-mu3", "unsure_rep.txt", "mu3", 300);
	quickxor_version("mu3", 3U, ver);
	env_add_simple(&env, fid, CL_MOVE, 0, "R1", "unsure_rep.txt", "", NULL, "new-mu3", ver, 0, &seq);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 0U && b == 0U);
	check_model_file(&model, "R1", "unsure_rep.txt", "from-service");
	CHECK(cl_model_count_live(&model, "R1", "rep_holder.txt") == 0U);
	CHECK(model_conflict_copies(&model) == 0U);

	/* 12c: a bin that fails keeps the creation, and a later round bins and drops it. */
	make_unsure_and_blocked(&env, &model, "new-mu6", "unsure_bin.txt", "mu6", 400);
	{
		struct cl_model_fault flt;

		memset(&flt, 0, sizeof(flt));
		flt.op_filter = 4;
		flt.kind = CL_MODEL_FAULT_OUTCOME;
		flt.outcome_kind = OL_UNKNOWN;
		flt.sticky = 1;
		cl_model_add_fault(&model, &flt);
	}
	quickxor_version("mu6", 3U, ver);
	env_add_simple(&env, "new-mu6", CL_REMOVE, 0, NULL, NULL, ver, NULL, NULL, NULL, 0, &seq);
	env_bypass_debounce_and_send(&env);
	CHECK(cl_model_count_live(&model, "R1", "unsure_bin.txt") == 1U);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(b == 1U);
	cl_model_clear_faults(&model);
	env_bypass_debounce_and_send(&env);
	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 0U && b == 0U);
	CHECK(cl_model_count_live(&model, "R1", "unsure_bin.txt") == 0U);
	CHECK(cl_model_find_live(&model, "R1", "unsure_bin.txt", &mi) == ENOENT);

	env_close(&env);
	cl_model_destroy(&model);
}

/* 1: the tree shows name straight in the top folder. */
static int
top_shows(
	struct test_env *env,
	const char *name)
{
	struct cl_seen seen;
	int error;

	cl_account_lock(env->acct);
	error = cl_tree_find(env->acct->tree, "R1", name, &seen);
	cl_account_unlock(env->acct);
	return error == 0 ? 1 : 0;
}

/*
 * Test 14: replaced_again.  A file moved over a second one, removed, renamed
 * or replaced itself before its first move over another was sent.
 */
static void
test_group14_replaced_again(const char *base)
{
	struct cl_model model;
	struct test_env env;
	char one[128];
	char two[128];
	char three[128];
	char v_one[64];
	char v_two[64];
	char v_three[64];
	char v_dead[64];
	struct ol_change change;
	struct cl_edit edit;
	uint64_t seq;
	size_t w;
	size_t b;
	unsigned kind;

	quickxor_version("one", 3U, v_one);
	quickxor_version("two", 3U, v_two);
	quickxor_version("three", 5U, v_three);
	quickxor_version("dead", 4U, v_dead);
	for (kind = 0U; kind < 7U; kind++) {
		char sub[16];

		(void)snprintf(sub, sizeof(sub), "g14_%u", kind);
		cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
		model.now_wall = fake_wall_now;
		CHECK(cl_model_put_file(&model, "R1", "one.txt", "one", 3U, 10, one) == 0);
		CHECK(cl_model_put_file(&model, "R1", "two.txt", "two", 3U, 20, two) == 0);
		CHECK(cl_model_put_file(&model, "R1", "three.txt", "three", 5U, 30, three) == 0);
		env_open(&env, base, sub, &model, 1, 0);
		env_sync_round(&env);

		/* Two goes over one, and nothing of it is sent yet. */
		env_add_simple(&env, two, CL_MOVE, 0, "R1", "one.txt", "", NULL, one, v_one, 0, &seq);
		CHECK(top_shows(&env, "one.txt") == 1 && top_shows(&env, "two.txt") == 0);

		if (kind == 0U) {
			/* It goes on over three: both names it took are settled. */
			env_add_simple(&env, two, CL_MOVE, 0, "R1", "three.txt", "", NULL, three, v_three, 0, &seq);
			CHECK(top_shows(&env, "one.txt") == 0);
		} else if (kind == 1U) {
			/* It is removed: neither shows. */
			env_add_simple(&env, two, CL_REMOVE, 0, NULL, NULL, v_two, NULL, NULL, NULL, 0, &seq);
			CHECK(top_shows(&env, "one.txt") == 0);
		} else if (kind == 2U || kind == 3U) {
			/* It is renamed, and a new file takes the name it had for a while. */
			env_add_simple(&env, two, CL_MOVE, 0, "R1", "four.txt", "", NULL, NULL, NULL, 0, &seq);
			CHECK(top_shows(&env, "one.txt") == 0);
			env_create_and_finish(&env, "new-g14", "R1", "one.txt", "fresh", 5U, 40);
		} else if (kind == 6U) {
			struct cl_write write;
			struct cl_store_result result;
			int fd;

			/* A file being written goes over it, and is renamed before it is closed. */
			CHECK(cl_store_create(env.store, "new-g14", "R1", "temp", &fd, &write) == 0);
			write_all_fd(fd, "fresh", 5U);
			(void)close(fd);
			free(write.name);
			free(write.replaces);
			free(write.replaces_version);
			write.name = strdup("four.txt");
			write.replaces = strdup(two);
			write.replaces_version = strdup(v_two);
			CHECK(cl_store_write_changed(env.store, &write) == 0);
			CHECK(cl_store_finish(env.store, write.file, 0, NULL, &result) == 0);
			cl_write_clear(&write);
			CHECK(top_shows(&env, "four.txt") == 1);
			CHECK(top_shows(&env, "one.txt") == 0);
		} else {
			/* It is saved again and then replaced itself by three. */
			env_modify_and_finish(&env, two, v_two, NULL, "R1", "one.txt", "dead", 4U, 50);
			memset(&change, 0, sizeof(change));
			change.object = three;
			change.base = "";
			memset(&edit, 0, sizeof(edit));
			edit.op = CL_MOVE;
			edit.parent = "R1";
			edit.name = "one.txt";
			edit.replaces = two;
			edit.replaces_version = v_two;
			edit.modified = -1;
			edit.sent[0].version = v_dead;
			edit.sent_count = 1U;
			cl_account_lock(env.acct);
			CHECK(cl_engine_add(env.acct, &change, &edit, &seq) == 0);
			cl_account_unlock(env.acct);
			CHECK(top_shows(&env, "one.txt") == 1 && top_shows(&env, "two.txt") == 0);
			env_create_and_finish(&env, "new-g14", "R1", "two.txt", "fresh", 5U, 60);
		}
		if (kind == 3U || kind == 5U) {
			struct cl_model_fault flt;

			/* The first call of each kind fails, so what waits for it is tried around it. */
			memset(&flt, 0, sizeof(flt));
			flt.kind = CL_MODEL_FAULT_OUTCOME;
			flt.outcome_kind = OL_FAILED;
			flt.op_filter = 3;
			cl_model_add_fault(&model, &flt);
			flt.op_filter = 2;
			cl_model_add_fault(&model, &flt);
		}
		for (seq = 0ULL; seq < 6ULL; seq++) {
			env_bypass_debounce_and_send(&env);
			env_retry_blocked(&env);
			fake_clock_advance(600000LL);
		}
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);
		env_sync_round(&env);
		CHECK(model_conflict_copies(&model) == 0U);

		if (kind == 0U) {
			check_model_file(&model, "R1", "three.txt", "two");
			CHECK(cl_model_count_live(&model, "R1", "one.txt") == 0U);
			CHECK(cl_model_count_live(&model, "R1", "two.txt") == 0U);
		} else if (kind == 1U) {
			CHECK(cl_model_count_live(&model, "R1", "one.txt") == 0U);
			CHECK(cl_model_count_live(&model, "R1", "two.txt") == 0U);
			CHECK(cl_model_has_bytes(&model, "one", 3U) != 0 && cl_model_has_bytes(&model, "two", 3U) != 0);
		} else if (kind < 4U) {
			check_model_file(&model, "R1", "four.txt", "two");
			check_model_file(&model, "R1", "one.txt", "fresh");
		} else if (kind == 6U) {
			check_model_file(&model, "R1", "four.txt", "fresh");
			CHECK(cl_model_count_live(&model, "R1", "one.txt") == 0U);
		} else {
			check_model_file(&model, "R1", "one.txt", "three");
			check_model_file(&model, "R1", "two.txt", "fresh");
			CHECK(cl_model_count_live(&model, "R1", "three.txt") == 0U);
		}
		env_close(&env);
		cl_model_destroy(&model);
	}
}

/*
 * A thing moved over another: what was replaced goes to the service's bin and
 * leaves the tree at once, although the next page of changes never comes.
 */
static void
test_binned_target_stays_away(const char *base)
{
	struct cl_model model;
	struct test_env env;
	struct cl_model_fault flt;
	struct cl_seen seen;
	char one[128];
	char two[128];
	char v_one[64];
	uint64_t seq;
	int error;

	quickxor_version("one", 3U, v_one);
	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	CHECK(cl_model_put_file(&model, "R1", "one.txt", "one", 3U, 10, one) == 0);
	CHECK(cl_model_put_file(&model, "R1", "two.txt", "two", 3U, 20, two) == 0);
	env_open(&env, base, "binned", &model, 1, 0);
	env_sync_round(&env);
	env_add_simple(&env, two, CL_MOVE, 0, "R1", "one.txt", "", NULL, one, v_one, 0, &seq);

	/* The move goes, and the page asked for after it fails. */
	memset(&flt, 0, sizeof(flt));
	flt.kind = CL_MODEL_FAULT_OUTCOME;
	flt.outcome_kind = OL_FAILED;
	flt.op_filter = 5;
	cl_model_add_fault(&model, &flt);
	env_bypass_debounce_and_send(&env);
	CHECK(model.faults[0].active == 0);

	CHECK(cl_model_count_live(&model, "R1", "one.txt") == 1U);
	cl_account_lock(env.acct);
	error = cl_tree_get(env.acct->tree, one, &seen);
	cl_account_unlock(env.acct);
	CHECK(error == ENOENT);
	CHECK(top_shows(&env, "one.txt") == 1 && top_shows(&env, "two.txt") == 0);

	/* The next round changes nothing about it. */
	env_sync_round(&env);
	CHECK(top_shows(&env, "one.txt") == 1);
	check_model_file(&model, "R1", "one.txt", "two");
	env_close(&env);
	cl_model_destroy(&model);
}

static void
test_tsan(const char *base)
{
	struct cl_model model;
	struct test_env env;
	pthread_t t1;
	pthread_t t2;
	struct side_ctx c1;
	struct side_ctx c2;
	uint64_t seq;
	int i;
	size_t w;
	size_t b;
	int tries;

	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.io_delay_ms = 2;
	env_open(&env, base, "tsan", &model, 0, 1);
	env_sync_round(&env);

	memset(&c1, 0, sizeof(c1));
	memset(&c2, 0, sizeof(c2));
	c1.env = &env;
	c2.env = &env;
	CHECK(pthread_create(&t1, NULL, side_sender_fn, &c1) == 0);
	CHECK(pthread_create(&t2, NULL, side_sender_fn, &c2) == 0);

	env_add_simple(&env, "new-ts-dir", CL_MAKE, 1, "R1", "ts_dir", "", NULL, NULL, NULL, 0, &seq);
	for (i = 0; i < 30; i++) {
		char obj[32];
		char nm[32];

		(void)snprintf(obj, sizeof(obj), "new-ts%d", i);
		(void)snprintf(nm, sizeof(nm), "ts%02d.txt", i);
		env_create_and_finish(&env, obj, "new-ts-dir", nm, "tsan-bytes", 10U, -1);
		if ((i % 10) == 0)
			env_sync_round(&env);
	}

	for (tries = 0; tries < 200; tries++) {
		ol_queue_counts(env.queue, &w, &b);
		if (w == 0U && b == 0U)
			break;
		(void)usleep(50000U);
	}
	cl_account_stop(env.acct);
	(void)pthread_join(t1, NULL);
	(void)pthread_join(t2, NULL);

	ol_queue_counts(env.queue, &w, &b);
	CHECK(w == 0U && b == 0U);
	env_close(&env);
	cl_model_destroy(&model);
}

/* Finds the one change that waits on something not at the service yet, and what it is on. */
static uint64_t
waiting_creation(
	struct test_env *env,
	char object[128])
{
	struct ol_change change;
	uint64_t after;
	uint64_t seq;

	after = 0ULL;
	seq = 0ULL;
	while (memset(&change, 0, sizeof(change)), ol_queue_next(env->queue, NULL, after, &change) == 0) {
		after = change.seq;
		if (change.op == CL_MAKE) {
			CHECK(seq == 0ULL);
			seq = change.seq;
			(void)snprintf(object, 128U, "%s", change.object);
		}
		ol_change_clear(&change);
	}
	CHECK(seq != 0ULL);
	return seq;
}

/*
 * Test 15: copy_worked_on.  A conflict's fork stops after it made the copy, and
 * the user works on the copy, on the file, or on both, before the fork is run
 * again.  Nothing the user saved may be lost, and a copy nobody touched stays
 * the only one.
 */
static void
test_group15_copy_worked_on(const char *base)
{
	struct cl_model model;
	struct test_env env;
	struct cl_model_fault flt;
	struct cl_model_item mi;
	struct cl_copy held;
	char fid[128];
	char copy[128];
	char v_first[64];
	char v_mine[64];
	uint64_t make_seq;
	uint64_t seq;
	size_t w;
	size_t b;
	size_t i;
	unsigned kind;
	unsigned round;

	quickxor_version("first", 5U, v_first);
	quickxor_version("mine", 4U, v_mine);
	for (kind = 0U; kind < 7U; kind++) {
		char sub[16];
		int unsent;

		/* Kinds 2 and 3 keep the copy from reaching the service. */
		unsent = (kind == 2U || kind == 3U) ? 1 : 0;
		(void)snprintf(sub, sizeof(sub), "g15_%u", kind);
		cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
		model.now_wall = fake_wall_now;
		CHECK(cl_model_put_file(&model, "R1", "wk.txt", "v0", 2U, 100, fid) == 0);
		env_open(&env, base, sub, &model, 1, 0);
		env_sync_round(&env);
		CHECK(cl_model_get_item(&model, fid, &mi) == 0);
		env_modify_and_finish(&env, fid, mi.version, NULL, "R1", "wk.txt", "first", 5U, 110);
		free(mi.bytes);
		CHECK(cl_model_update_file(&model, fid, "remote", 6U, 105) == 0);

		/* The fork makes the copy and stops before it is through. */
		if (unsent != 0) {
			memset(&flt, 0, sizeof(flt));
			flt.op_filter = 1;
			flt.kind = CL_MODEL_FAULT_CUT_BEFORE;
			flt.sticky = 1;
			cl_model_add_fault(&model, &flt);
		}
		(void)snprintf(g_eng_fail_tag, sizeof(g_eng_fail_tag), "fork_step5_fail");
		g_eng_fail_err = ENOSPC;
		env_bypass_debounce_and_send(&env);
		cl_model_clear_faults(&model);
		copy[0] = '\0';
		make_seq = 0ULL;
		if (unsent != 0) {
			make_seq = waiting_creation(&env, copy);
		} else {
			for (i = 0U; i < model.item_count; i++) {
				if (strstr(model.items[i].name, " (Conflict ") != NULL)
					(void)snprintf(copy, sizeof(copy), "%s", model.items[i].id);
			}
		}
		CHECK(copy[0] != '\0');

		/* The user works on the copy (0, 1, 2, 5, 6) or gives it up (3). */
		if (kind == 3U) {
			CHECK(ol_queue_discard(env.queue, make_seq) == 0);
			cl_account_lock(env.acct);
			CHECK(cl_account_sync_locked(env.acct) == 0);
			cl_account_unlock(env.acct);
		} else if (kind != 4U) {
			env_modify_and_finish(&env, copy, v_first, NULL, "R1", "copy.txt", "mine", 4U, 120);
		}

		/* And on the file: saves it (0, 2, 3, 4, 6) or removes it (1). */
		if (kind == 1U)
			env_add_simple(&env, fid, CL_REMOVE, 0, NULL, NULL, v_first, NULL, NULL, NULL, 0, &seq);
		else if (kind != 5U)
			env_modify_and_finish(&env, fid, v_first, NULL, "R1", "wk.txt", "later", 5U, 130);

		/* The second fork stops too (6), and the copy it went on with is not made anew. */
		if (kind == 6U) {
			(void)snprintf(g_eng_fail_tag, sizeof(g_eng_fail_tag), "fork_step5_fail");
			g_eng_fail_err = ENOSPC;
			env_bypass_debounce_and_send(&env);
		}
		for (round = 0U; round < 6U; round++) {
			fake_clock_advance(600000LL);
			env_retry_blocked(&env);
			env_bypass_debounce_and_send(&env);
		}
		g_eng_fail_tag[0] = '\0';
		ol_queue_counts(env.queue, &w, &b);
		CHECK(w == 0U && b == 0U);

		/* The service keeps its own change, and every save of the user is somewhere. */
		check_model_file(&model, "R1", "wk.txt", "remote");
		printf("copy_worked_on: kind %u: %zu copies, mine %d, later %d\n", kind,
		       model_conflict_copies(&model),
		       cl_model_has_bytes(&model, "mine", 4U), cl_model_has_bytes(&model, "later", 5U));
		if (kind != 3U && kind != 4U)
			CHECK(cl_model_has_bytes(&model, "mine", 4U) == 1);
		if (kind != 1U && kind != 5U)
			CHECK(cl_model_has_bytes(&model, "later", 5U) == 1);
		if (kind == 5U) {
			/* What the user has of the copy on this machine is still the user's own. */
			memset(&held, 0, sizeof(held));
			CHECK(cl_store_copy(env.store, copy, &held) == 0);
			CHECK(strcmp(held.version, v_mine) == 0);
			cl_copy_clear(&held);
		}
		CHECK(model_conflict_copies(&model) == ((kind == 0U || kind == 2U || kind == 6U) ? 2U : 1U));
		env_close(&env);
		cl_model_destroy(&model);
	}
}

/* The list counts seen before each page of the model is fetched, and the page call that fails. */
static struct cl_account *g_list_account;
static void (*g_list_page)(void *remote, struct cl_line *line, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static struct cl_list_state g_list_seen[8];
static unsigned g_list_calls;
static unsigned g_list_fail_at;		/* the call that fails, from 1; 0: none */

static void
list_page(
	void *remote,
	struct cl_line *line,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	CHECK(g_list_calls < sizeof(g_list_seen) / sizeof(g_list_seen[0]));
	cl_account_lock(g_list_account);
	cl_engine_list(g_list_account, &g_list_seen[g_list_calls]);
	cl_account_unlock(g_list_account);
	g_list_calls++;
	if (g_list_calls == g_list_fail_at) {
		outcome->kind = OL_SERVER;
		return;
	}
	g_list_page(remote, line, mark, whole, page, outcome);
}

/* Runs one round, whose page call fail_at fails (0: none does). */
static void
list_round(
	struct test_env *env,
	unsigned fail_at)
{
	struct ol_outcome out;
	int again;

	g_list_account = env->acct;
	g_list_calls = 0U;
	g_list_fail_at = fail_at;
	memset(g_list_seen, 0, sizeof(g_list_seen));
	memset(&out, 0, sizeof(out));
	again = 0;
	CHECK(cl_engine_round(env->acct, NULL, &again, &out) == 0);
	CHECK(fail_at != 0U ? out.kind == OL_SERVER : out.kind == OL_DONE);
	ol_outcome_clear(&out);
}

static void
list_check(
	const struct cl_list_state *list,
	int open,
	int64_t done,
	int64_t total,
	int line)
{
	if (list->open != open || list->done != done || list->total != total) {
		printf("list at line %d: open %d done %lld total %lld, not %d %lld %lld\n", line,
		       list->open, (long long)list->done, (long long)list->total,
		       open, (long long)done, (long long)total);
		CHECK(0);
	}
}

/* The account's own view and the table's record say the same. */
static void
list_check_both(
	struct test_env *env,
	int open,
	int64_t done,
	int64_t total,
	int line)
{
	struct cl_list_state list;
	struct mj_value *root;
	void *value;
	size_t length;
	int64_t number;

	cl_account_lock(env->acct);
	cl_engine_list(env->acct, &list);
	cl_account_unlock(env->acct);
	list_check(&list, open, done, total, line);

	value = NULL;
	length = 0U;
	root = NULL;
	CHECK(ol_db_get(env->db, "k/list", &value, &length) == 0);
	CHECK(value != NULL && ol_json_parse(value, length, &root) == 0);
	number = -2;
	CHECK(ol_json_integer(root, "open", &number) == 0 && number == open);
	CHECK(ol_json_integer(root, "done", &number) == 0 && number == done);
	CHECK(ol_json_integer(root, "total", &number) == 0 && number == total);
	mj_free(root);
	free(value);
}

static void
list_put_files(
	struct cl_model *model,
	unsigned first,
	unsigned count)
{
	char name[32];
	char id[128];
	unsigned i;

	for (i = 0U; i < count; i++) {
		(void)snprintf(name, sizeof(name), "f%u.txt", first + i);
		CHECK(cl_model_put_file(model, "R1", name, "x", 1U, 100, id) == 0);
	}
}

/* How many keys of the service's items were walked in the database, and a commit to make at the first of them. */
static unsigned g_walk_items;
static struct test_env *g_walk_env;

int __real_ol_db_next(struct ol_db *db, const char *prefix, const char *after, char *key, size_t room);
int __wrap_ol_db_next(struct ol_db *db, const char *prefix, const char *after, char *key, size_t room);

/* Counts the walk over the service's items, and commits a new name of the first one while they are walked. */
int
__wrap_ol_db_next(
	struct ol_db *db,
	const char *prefix,
	const char *after,
	char *key,
	size_t room)
{
	struct test_env *env;
	struct ol_batch *batch;
	void *value;
	char *name;
	size_t length;
	int error;

	error = __real_ol_db_next(db, prefix, after, key, room);
	if (error != 0 || prefix == NULL || strcmp(prefix, "i/drive/") != 0)
		return error;
	g_walk_items++;

	/* The last item walked has been passed by the time its new name is committed. */
	env = g_walk_env;
	if (env == NULL || after == NULL)
		return error;
	g_walk_env = NULL;
	value = NULL;
	batch = NULL;
	CHECK(ol_db_get(db, after, &value, &length) == 0);
	name = strstr(value, ".txt");
	CHECK(name != NULL);
	memcpy(name, ".new", 4U);
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, after, value, length) == 0);
	CHECK(ol_db_commit(db, batch) == 0);
	ol_batch_free(batch);
	free(value);
	return error;
}

/* How many of the root's objects have a name with the given end. */
static unsigned
count_names(
	struct test_env *env,
	const char *end)
{
	const char *object;
	const char *parent;
	const char *name;
	size_t at;
	size_t length;
	unsigned count;

	count = 0U;
	at = 0U;
	while (cl_tree_service_inside(env->acct->tree, env->model->root_id, &at, &object) == 0) {
		CHECK(cl_tree_service_at(env->acct->tree, object, &parent, &name) == 0);
		length = strlen(name);
		if (length > strlen(end) && strcmp(name + length - strlen(end), end) == 0)
			count++;
	}
	return count;
}

/*
 * Test 17: an account that opens walks its items once, and a commit made while
 * it does is in the tree at the next lock.
 */
static void
test_group17_one_walk_at_start(const char *base)
{
	struct cl_model model;
	struct test_env env;
	unsigned round;

	/* An account with 60 files, closed again. */
	cl_model_init(&model, 'w', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	list_put_files(&model, 0U, 60U);
	env_open(&env, base, "g17", &model, 1, 0);
	env_sync_round(&env);
	env_close(&env);

	/* Without and then with a commit in the middle of the walk. */
	for (round = 0U; round < 2U; round++) {
		g_walk_items = 0U;
		g_walk_env = round != 0U ? &env : NULL;
		env_open(&env, base, "g17", &model, 1, 0);
		g_walk_env = NULL;
		cl_account_lock(env.acct);
		CHECK(count_names(&env, ".txt") == 60U - round);
		CHECK(count_names(&env, ".new") == round);
		cl_account_unlock(env.acct);
		if (g_walk_items > 62U)
			printf("the items were walked more than once: %u keys\n", g_walk_items);
		CHECK(g_walk_items >= 60U && g_walk_items <= 62U);
		env_close(&env);
	}
	cl_model_destroy(&model);
}

/* Which reading of a service item from now on fails for want of memory; 0 for none. */
static unsigned g_read_fails;

int __real_cl_item_read(const void *bytes, size_t length, struct cl_item *item);
int __wrap_cl_item_read(const void *bytes, size_t length, struct cl_item *item);

/* Reads a service item, or fails when its turn has come. */
int
__wrap_cl_item_read(
	const void *bytes,
	size_t length,
	struct cl_item *item)
{
	int error;

	if (g_read_fails != 0U) {
		g_read_fails--;
		if (g_read_fails == 0U)
			return ENOMEM;
	}
	error = __real_cl_item_read(bytes, length, item);
	return error;
}

/*
 * Test 18: an item that could not be read for want of memory is not taken to
 * be gone: once there is memory the tree has all that the database has.
 */
static void
test_group18_item_not_read(const char *base)
{
	struct cl_model model;
	struct test_env env;
	struct ol_batch *batch;
	char first[OL_DB_KEY_MAX + 1U];
	char key[OL_DB_KEY_MAX + 1U];
	char *name;
	void *value;
	size_t length;
	unsigned turn;

	/* An account with six files. */
	cl_model_init(&model, 'm', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	list_put_files(&model, 0U, 6U);
	env_open(&env, base, "g18", &model, 1, 0);
	env_sync_round(&env);
	cl_account_lock(env.acct);
	CHECK(count_names(&env, ".txt") == 6U);
	cl_account_unlock(env.acct);

	/* The first item that is a file. */
	first[0] = '\0';
	for (;;) {
		CHECK(ol_db_next(env.db, "i/drive/", first[0] != '\0' ? first : NULL, key, sizeof(key)) == 0);
		(void)snprintf(first, sizeof(first), "%s", key);
		CHECK(ol_db_get(env.db, key, &value, &length) == 0);
		name = memmem(value, length, ".txt", 4U);
		free(value);
		if (name != NULL)
			break;
	}

	/* The item is written again, and each reading in turn fails: that of the change and those of the making anew. */
	for (turn = 1U; turn <= 9U; turn++) {
		CHECK(ol_db_get(env.db, first, &value, &length) == 0);
		CHECK(ol_batch_new(&batch) == 0);
		CHECK(ol_batch_put(batch, first, value, length) == 0);
		CHECK(ol_db_commit(env.db, batch) == 0);
		ol_batch_free(batch);
		free(value);
		g_read_fails = turn;
		cl_account_lock(env.acct);
		cl_account_unlock(env.acct);
		g_read_fails = 0U;
		cl_account_lock(env.acct);
		CHECK(count_names(&env, ".txt") == 6U);
		cl_account_unlock(env.acct);
	}
	env_close(&env);
	cl_model_destroy(&model);
}

/*
 * Test 16: the counts of a whole list, page by page, kept over a stop and a
 * fetch of everything again; a check for changes does not count.
 */
static void
test_group16_list_counts(const char *base)
{
	struct cl_model model;
	struct test_env env;
	struct cl_list_state list;
	struct ol_batch *batch;
	void *before;
	void *after;
	size_t before_length;
	size_t after_length;

	/* A first fetch of 120 items (the root is one) in pages of 50. */
	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	list_put_files(&model, 0U, 119U);
	CHECK(model.item_count == 120U);
	g_list_page = model.vtable.page;
	model.vtable.page = list_page;
	env_open(&env, base, "g16a", &model, 1, 0);
	list_round(&env, 0U);
	CHECK(g_list_calls == 3U);
	list_check(&g_list_seen[1], 1, 50, -1, __LINE__);
	list_check(&g_list_seen[2], 1, 100, -1, __LINE__);
	list_check_both(&env, 0, 120, -1, __LINE__);

	/* Everything again: the whole is what the list before had. */
	CHECK(ol_sync_reset(env.db, "drive") == 0);
	list_round(&env, 0U);
	list_check(&g_list_seen[1], 1, 50, 120, __LINE__);
	list_check_both(&env, 0, 120, 120, __LINE__);

	/* More items than before: the count goes past the whole. */
	list_put_files(&model, 200U, 30U);
	CHECK(ol_sync_reset(env.db, "drive") == 0);
	list_round(&env, 0U);
	list_check(&g_list_seen[2], 1, 100, 120, __LINE__);
	list_check_both(&env, 0, 150, 120, __LINE__);

	/* A check for changes leaves the record as it was. */
	list_put_files(&model, 300U, 1U);
	before = NULL;
	CHECK(ol_db_get(env.db, "k/list", &before, &before_length) == 0);
	list_round(&env, 0U);
	after = NULL;
	CHECK(ol_db_get(env.db, "k/list", &after, &after_length) == 0);
	CHECK(before != NULL && after != NULL && before_length == after_length && memcmp(before, after, before_length) == 0);
	free(before);
	free(after);
	list_check_both(&env, 0, 150, 120, __LINE__);
	env_close(&env);
	cl_model_destroy(&model);

	/* A first fetch stopped after two pages goes on from there after a restart. */
	cl_model_init(&model, 'q', 1, 0, CL_NAMES_ONEDRIVE);
	model.now_wall = fake_wall_now;
	list_put_files(&model, 0U, 119U);
	model.vtable.page = list_page;
	env_open(&env, base, "g16b", &model, 1, 0);
	list_round(&env, 3U);
	list_check_both(&env, 1, 100, -1, __LINE__);
	env_close(&env);
	env_open(&env, base, "g16b", &model, 1, 0);
	CHECK(cl_engine_list_load(env.acct) == 0);
	list_check_both(&env, 1, 100, -1, __LINE__);
	list_round(&env, 0U);
	list_check_both(&env, 0, 120, -1, __LINE__);
	env_close(&env);

	/* A list under way without its record starts from the items held, its whole unknown. */
	env_open(&env, base, "g16c", &model, 1, 0);
	CHECK(cl_engine_list_load(env.acct) == 0);
	cl_account_lock(env.acct);
	cl_engine_list(env.acct, &list);
	cl_account_unlock(env.acct);
	list_check(&list, 0, 0, -1, __LINE__);
	list_round(&env, 2U);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_delete(batch, "k/list") == 0);
	CHECK(ol_db_commit(env.db, batch) == 0);
	ol_batch_free(batch);
	list_round(&env, 0U);
	list_check(&g_list_seen[1], 1, 100, -1, __LINE__);
	list_check_both(&env, 0, 120, -1, __LINE__);
	env_close(&env);
	cl_model_destroy(&model);
}

int
main(int argc, char **argv)
{
	const char *mode;
	const char *base;

	if (argc != 3) {
		fprintf(stderr, "usage: %s <all|tsan> DIR\n", argv[0]);
		return 2;
	}
	mode = argv[1];
	base = argv[2];
	(void)mkdir(base, 0700);

	if (strcmp(mode, "walk") == 0) {
		test_group17_one_walk_at_start(base);
		test_group18_item_not_read(base);
	} else if (strcmp(mode, "again") == 0) {
		test_group14_replaced_again(base);
	} else if (strcmp(mode, "binned") == 0) {
		test_binned_target_stays_away(base);
	} else if (strcmp(mode, "worked") == 0) {
		test_group15_copy_worked_on(base);
	} else if (strcmp(mode, "two") == 0) {
		test_group13_two_machines(base);
	} else if (strcmp(mode, "all") == 0) {
		test_group1_ops_and_sent_twice(base);
		test_group2_same_mark_other_bytes(base);
		test_group3_service_rewrites_bytes(base);
		test_group4_became_rebuild_remove(base);
		test_group5_offline_and_parallel(base);
		test_group6_one_stuck_others_go(base);
		test_group7_classifications_and_debounce(base);
		test_group8_conflict_table(base);
		test_group9_stuck_then_changed(base);
		test_group10_race_scenarios(base);
		test_group11_forked_killed(base);
		test_group12_made_unsure_removed(base);
		test_group14_replaced_again(base);
		test_group15_copy_worked_on(base);
		test_group13_two_machines(base);
		test_binned_target_stays_away(base);
		test_group16_list_counts(base);
		test_group17_one_walk_at_start(base);
		test_group18_item_not_read(base);
		printf("cloud-engine (all): PASS\n");
	} else if (strcmp(mode, "tsan") == 0) {
		test_tsan(base);
		printf("cloud-engine (tsan): PASS\n");
	} else {
		fprintf(stderr, "unknown mode: %s\n", mode);
		return 2;
	}
	return 0;
}
