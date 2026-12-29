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

#ifdef CL_ENGINE_TEST_HOOKS
static char g_eng_stop_tag[64];
static int g_eng_stop_skip;
static char g_eng_fail_tag[64];
static int g_eng_fail_err;
static int g_skip_fsync;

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

static void
env_bypass_debounce_and_send(struct test_env *env)
{
	int64_t next_time;
	int again;

	fake_clock_advance(15000LL);
	env_fast_forward_queue_timers(env);
	do {
		next_time = 0;
		again = 0;
		CHECK(cl_engine_sender_step(env->acct, NULL, &next_time, &again) == 0);
	} while (again != 0);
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
