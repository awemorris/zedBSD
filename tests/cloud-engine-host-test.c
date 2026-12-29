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
		next_time = 0;
		again = 0;
		CHECK(cl_engine_sender_step(env->acct, NULL, &next_time, &again) == 0);
	} while (again != 0);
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
		if (m->items[i].used == 0 || strstr(m->items[i].name, "\xe7\xab\xb6\xe5\x90\x88") == NULL)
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
		"fork_after_step4_discard",
		"fork_after_step5_store",
		"fork_after_step5_tree",
		"fork_before_step6"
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
			CHECK(w == (size_t)fcnt + 1U && b == 0U);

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
				(void)snprintf(g_eng_fail_tag, sizeof(g_eng_fail_tag), "fork_step4_discard_fail");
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
			(void)snprintf(g_eng_fail_tag, sizeof(g_eng_fail_tag), "fork_step4_discard_fail");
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

	if (strcmp(mode, "all") == 0) {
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
