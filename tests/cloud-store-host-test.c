/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for cloudsync/store.[ch] with real ol_db and ol_queue.
 */

#include "userland/desktop/cloudsync/hash.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/ranges.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/tls.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define RESCUE_FILES	24U
#define RESCUE_BYTES	200000U		/* more than one of the store's reads */
#define RESCUE_FILE	0x100000001ULL	/* the first number a new account gives */

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

struct test_sha256 {
	uint32_t state[8];
	uint64_t bit_len;
	uint8_t block[64];
	size_t used;
};

struct fake_remote_item {
	char id[128];
	char parent[128];
	char name[256];
	char version[64];
	unsigned char *bytes;
	size_t len;
	char sha256[65];
	int gone;
};

struct fake_service {
	struct fake_remote_item items[512];
	size_t count;
	uint64_t next_id;
	uint64_t next_ver;
};

struct test_acct {
	char root[512];
	char db_path[1024];
	char rescue_dir[1024];
	char boot[33];
	int64_t now_sec;
	unsigned damaged;
	pthread_mutex_t acct_lock;
	struct ol_db *db;
	struct ol_queue *queue;
	struct cl_store *store;
	struct fake_service *srv;
	int fail_add_once;
	int fail_add_errno;
	void (*during_hash)(void *ctx);
	void *during_hash_ctx;
};

struct model_entry {
	int active;
	char object[128];
	uint64_t file;
	unsigned char *bytes;
	size_t len;
	char sha256[65];
	int in_kw;
	int delivered;
};

static int64_t g_test_clock = 1700000000LL;
static int g_test_failures = 0;

/* The folder the stores opened rescue into, as accounts of one service do; empty for one each. */
static char g_shared_rescue[1024];

#ifdef CL_STORE_TEST_HOOKS
static char g_stop_tag[64];
static int g_stop_skip = 0;

static int g_hook_fsync_fail = 0;
static int g_hook_fsync_skip = 0;
static int g_hook_fsync_errno = ENOSPC;
static int g_hook_fsync_noop = 0;

static int g_hook_link_fail = 0;
static int g_hook_link_skip = 0;
static int g_hook_link_errno = ENOSPC;

static int g_hook_rename_fail = 0;
static int g_hook_rename_skip = 0;
static int g_hook_rename_errno = ENOSPC;

static int g_hook_unlink_fail = 0;
static int g_hook_unlink_errno = EIO;

static int g_hook_write_fail = 0;
static int g_hook_write_skip = 0;
static int g_hook_write_errno = ENOSPC;

static int g_hook_statvfs_active = 0;
static uint64_t g_hook_statvfs_total = 0ULL;
static uint64_t g_hook_statvfs_avail = 0ULL;

static int g_hook_db_pwrite_fail = 0;
static int g_hook_db_pwrite_skip = 0;
static int g_hook_db_pwrite_errno = ENOSPC;

static int g_hook_db_fsync_fail = 0;
static int g_hook_db_fsync_errno = EIO;

static void
reset_all_hooks(void)
{
	g_stop_tag[0] = '\0';
	g_stop_skip = 0;
	g_hook_fsync_fail = 0;
	g_hook_fsync_skip = 0;
	g_hook_fsync_errno = ENOSPC;
	g_hook_link_fail = 0;
	g_hook_link_skip = 0;
	g_hook_link_errno = ENOSPC;
	g_hook_rename_fail = 0;
	g_hook_rename_skip = 0;
	g_hook_rename_errno = ENOSPC;
	g_hook_unlink_fail = 0;
	g_hook_unlink_errno = EIO;
	g_hook_write_fail = 0;
	g_hook_write_skip = 0;
	g_hook_write_errno = ENOSPC;
	g_hook_statvfs_active = 0;
	g_hook_db_pwrite_fail = 0;
	g_hook_db_pwrite_skip = 0;
	g_hook_db_pwrite_errno = ENOSPC;
	g_hook_db_fsync_fail = 0;
	g_hook_db_fsync_errno = EIO;
}

void
cl_store_test_stop_hook(
	const char *tag)
{
	if (g_stop_tag[0] != '\0' && tag != NULL && strcmp(g_stop_tag, tag) == 0) {
		if (g_stop_skip > 0) {
			g_stop_skip--;
			return;
		}
		raise(SIGKILL);
	}
}

void
ol_test_stop_hook(
	const char *tag)
{
	if (g_stop_tag[0] != '\0' && tag != NULL && strcmp(g_stop_tag, tag) == 0) {
		if (g_stop_skip > 0) {
			g_stop_skip--;
			return;
		}
		raise(SIGKILL);
	}
}

int
cl_store_test_fsync(
	int fd)
{
	if (g_hook_fsync_fail != 0) {
		if (g_hook_fsync_skip > 0) {
			g_hook_fsync_skip--;
			return fsync(fd);
		}
		g_hook_fsync_fail = 0;
		errno = g_hook_fsync_errno;
		return -1;
	}
	if (g_hook_fsync_noop != 0)
		return 0;
	return fsync(fd);
}

int
cl_store_test_link(
	const char *oldpath,
	const char *newpath)
{
	if (g_hook_link_fail != 0) {
		if (g_hook_link_skip > 0) {
			g_hook_link_skip--;
			return link(oldpath, newpath);
		}
		g_hook_link_fail = 0;
		errno = g_hook_link_errno;
		return -1;
	}
	return link(oldpath, newpath);
}

int
cl_store_test_rename(
	const char *oldpath,
	const char *newpath)
{
	if (g_hook_rename_fail != 0) {
		if (g_hook_rename_skip > 0) {
			g_hook_rename_skip--;
			return rename(oldpath, newpath);
		}
		g_hook_rename_fail = 0;
		errno = g_hook_rename_errno;
		return -1;
	}
	return rename(oldpath, newpath);
}

int
cl_store_test_unlink(
	const char *path)
{
	if (g_hook_unlink_fail != 0) {
		g_hook_unlink_fail = 0;
		errno = g_hook_unlink_errno;
		return -1;
	}
	return unlink(path);
}

int
cl_store_test_statvfs(
	const char *path,
	struct statvfs *buf)
{
	if (g_hook_statvfs_active != 0) {
		memset(buf, 0, sizeof(*buf));
		buf->f_bsize = 4096UL;
		buf->f_frsize = 4096UL;
		buf->f_blocks = (fsblkcnt_t)(g_hook_statvfs_total / 4096ULL);
		buf->f_bfree = (fsblkcnt_t)(g_hook_statvfs_avail / 4096ULL);
		buf->f_bavail = buf->f_bfree;
		return 0;
	}
	return statvfs(path, buf);
}

ssize_t
cl_store_test_write(
	int fd,
	const void *buf,
	size_t count)
{
	if (g_hook_write_fail != 0) {
		if (g_hook_write_skip > 0) {
			g_hook_write_skip--;
			return write(fd, buf, count);
		}
		g_hook_write_fail = 0;
		errno = g_hook_write_errno;
		return -1;
	}
	return write(fd, buf, count);
}

ssize_t
ol_db_test_pwrite(
	int fd,
	const void *buf,
	size_t count,
	off_t offset)
{
	if (g_hook_db_pwrite_fail != 0) {
		if (g_hook_db_pwrite_skip > 0) {
			g_hook_db_pwrite_skip--;
			return pwrite(fd, buf, count, offset);
		}
		g_hook_db_pwrite_fail = 0;
		errno = g_hook_db_pwrite_errno;
		return -1;
	}
	return pwrite(fd, buf, count, offset);
}

int
ol_db_test_fsync(
	int fd)
{
	if (g_hook_db_fsync_fail != 0) {
		g_hook_db_fsync_fail = 0;
		errno = g_hook_db_fsync_errno;
		return -1;
	}
	if (g_hook_fsync_noop != 0)
		return 0;
	return fsync(fd);
}

int
ol_db_test_ftruncate(
	int fd,
	off_t length)
{
	return ftruncate(fd, length);
}

int
ol_db_test_rename(
	const char *old_path,
	const char *new_path)
{
	return rename(old_path, new_path);
}

void
ol_db_test_compact_stage(
	int stage)
{
	(void)stage;
}
#endif

#ifndef TSAN_ONLY
static uint64_t
rng_next(
	uint64_t *state)
{
	uint64_t x;

	x = *state;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	*state = x;
	return x * 2685821657736338717ULL;
}
#endif

static void
sha256_init(
	struct test_sha256 *ctx)
{
	ctx->state[0] = 0x6a09e667U;
	ctx->state[1] = 0xbb67ae85U;
	ctx->state[2] = 0x3c6ef372U;
	ctx->state[3] = 0xa54ff53aU;
	ctx->state[4] = 0x510e527fU;
	ctx->state[5] = 0x9b05688cU;
	ctx->state[6] = 0x1f83d9abU;
	ctx->state[7] = 0x5be0cd19U;
	ctx->bit_len = 0ULL;
	ctx->used = 0U;
}

static void
sha256_transform(
	struct test_sha256 *ctx,
	const uint8_t block[64])
{
	static const uint32_t k[64] = {
		0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
		0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
		0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
		0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
		0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
		0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
		0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
		0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
		0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
		0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
		0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
		0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
		0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
		0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
		0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
		0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
	};
	uint32_t w[64];
	uint32_t a, b, c, d, e, f, g, h;
	uint32_t s0, s1, ch, maj, t1, t2;
	unsigned i;

	for (i = 0U; i < 16U; i++) {
		w[i] = ((uint32_t)block[i * 4U] << 24U) |
		       ((uint32_t)block[i * 4U + 1U] << 16U) |
		       ((uint32_t)block[i * 4U + 2U] << 8U) |
		       (uint32_t)block[i * 4U + 3U];
	}
	for (i = 16U; i < 64U; i++) {
		s0 = ((w[i - 15U] >> 7U) | (w[i - 15U] << 25U)) ^
		     ((w[i - 15U] >> 18U) | (w[i - 15U] << 14U)) ^
		     (w[i - 15U] >> 3U);
		s1 = ((w[i - 2U] >> 17U) | (w[i - 2U] << 15U)) ^
		     ((w[i - 2U] >> 19U) | (w[i - 2U] << 13U)) ^
		     (w[i - 2U] >> 10U);
		w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
	}
	a = ctx->state[0];
	b = ctx->state[1];
	c = ctx->state[2];
	d = ctx->state[3];
	e = ctx->state[4];
	f = ctx->state[5];
	g = ctx->state[6];
	h = ctx->state[7];
	for (i = 0U; i < 64U; i++) {
		s1 = ((e >> 6U) | (e << 26U)) ^ ((e >> 11U) | (e << 21U)) ^ ((e >> 25U) | (e << 7U));
		ch = (e & f) ^ ((~e) & g);
		t1 = h + s1 + ch + k[i] + w[i];
		s0 = ((a >> 2U) | (a << 30U)) ^ ((a >> 13U) | (a << 19U)) ^ ((a >> 22U) | (a << 10U));
		maj = (a & b) ^ (a & c) ^ (b & c);
		t2 = s0 + maj;
		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}
	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;
	ctx->state[4] += e;
	ctx->state[5] += f;
	ctx->state[6] += g;
	ctx->state[7] += h;
}

static void
sha256_update(
	struct test_sha256 *ctx,
	const void *bytes,
	size_t len)
{
	const uint8_t *p;
	size_t i;

	p = (const uint8_t *)bytes;
	for (i = 0U; i < len; i++) {
		ctx->block[ctx->used++] = p[i];
		ctx->bit_len += 8ULL;
		if (ctx->used == 64U) {
			sha256_transform(ctx, ctx->block);
			ctx->used = 0U;
		}
	}
}

static void
sha256_final_hex(
	struct test_sha256 *ctx,
	char hex[65])
{
	static const char digits[] = "0123456789abcdef";
	uint64_t bits;
	size_t i;

	bits = ctx->bit_len;
	ctx->block[ctx->used++] = 0x80U;
	if (ctx->used > 56U) {
		while (ctx->used < 64U)
			ctx->block[ctx->used++] = 0U;
		sha256_transform(ctx, ctx->block);
		ctx->used = 0U;
	}
	while (ctx->used < 56U)
		ctx->block[ctx->used++] = 0U;
	for (i = 0U; i < 8U; i++)
		ctx->block[56U + i] = (uint8_t)((bits >> ((7U - i) * 8U)) & 0xffU);
	sha256_transform(ctx, ctx->block);
	for (i = 0U; i < 8U; i++) {
		hex[i * 8U + 0U] = digits[(ctx->state[i] >> 28U) & 0x0fU];
		hex[i * 8U + 1U] = digits[(ctx->state[i] >> 24U) & 0x0fU];
		hex[i * 8U + 2U] = digits[(ctx->state[i] >> 20U) & 0x0fU];
		hex[i * 8U + 3U] = digits[(ctx->state[i] >> 16U) & 0x0fU];
		hex[i * 8U + 4U] = digits[(ctx->state[i] >> 12U) & 0x0fU];
		hex[i * 8U + 5U] = digits[(ctx->state[i] >> 8U) & 0x0fU];
		hex[i * 8U + 6U] = digits[(ctx->state[i] >> 4U) & 0x0fU];
		hex[i * 8U + 7U] = digits[ctx->state[i] & 0x0fU];
	}
	hex[64] = '\0';
}

static void
sha256_bytes_hex(
	const void *bytes,
	size_t len,
	char hex[65])
{
	struct test_sha256 ctx;

	sha256_init(&ctx);
	sha256_update(&ctx, bytes, len);
	sha256_final_hex(&ctx, hex);
}

static void
compute_hashes_buf(
	const void *bytes,
	size_t len,
	char version[513],
	char sha256[65])
{
	struct cl_quickxor qx;
	char qx_b64[29];

	cl_quickxor_begin(&qx);
	cl_quickxor_add(&qx, bytes, len);
	cl_quickxor_end(&qx, qx_b64);
	(void)snprintf(version, 513U, "q:%s", qx_b64);
	sha256_bytes_hex(bytes, len, sha256);
}

static void
test_hash_fd_cb(
	int descriptor,
	uint64_t size,
	struct ol_cancel *cancel,
	char version[513],
	char sha256[65],
	int *error)
{
	struct cl_quickxor qx;
	struct test_sha256 sctx;
	char qx_b64[29];
	unsigned char buf[16384];
	uint64_t done;

	(void)size;
	*error = 0;
	version[0] = '\0';
	sha256[0] = '\0';
	if (lseek(descriptor, 0, SEEK_SET) < 0) {
		*error = errno;
		return;
	}
	cl_quickxor_begin(&qx);
	sha256_init(&sctx);
	done = 0ULL;
	for (;;) {
		ssize_t got;

		if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
			*error = ECANCELED;
			return;
		}
		got = read(descriptor, buf, sizeof(buf));
		if (got < 0) {
			if (errno == EINTR)
				continue;
			*error = errno;
			return;
		}
		if (got == 0)
			break;
		cl_quickxor_add(&qx, buf, (size_t)got);
		sha256_update(&sctx, buf, (size_t)got);
		done += (uint64_t)got;
	}
	(void)done;
	cl_quickxor_end(&qx, qx_b64);
	(void)snprintf(version, 513U, "q:%s", qx_b64);
	sha256_final_hex(&sctx, sha256);
}

static int64_t
test_now_cb(void)
{
	return g_test_clock;
}

static struct fake_remote_item *
srv_find(
	struct fake_service *srv,
	const char *id)
{
	size_t i;

	if (srv == NULL || id == NULL)
		return NULL;
	for (i = 0U; i < srv->count; i++) {
		if (strcmp(srv->items[i].id, id) == 0)
			return &srv->items[i];
	}
	return NULL;
}

#ifndef TSAN_ONLY
static void
srv_put_item(
	struct fake_service *srv,
	struct ol_db *db,
	const char *id,
	const char *parent,
	const char *name,
	const char *version,
	const void *bytes,
	size_t len)
{
	struct fake_remote_item *it;
	struct cl_item ci;
	char *json;
	size_t json_len;
	unsigned char *ibuf;
	size_t ilen;
	char ikey[OL_DB_KEY_MAX + 1U];
	struct ol_batch *batch;

	it = srv_find(srv, id);
	if (it == NULL) {
		CHECK(srv->count < 512U);
		it = &srv->items[srv->count++];
		memset(it, 0, sizeof(*it));
		(void)snprintf(it->id, sizeof(it->id), "%s", id);
	}
	(void)snprintf(it->parent, sizeof(it->parent), "%s", parent);
	(void)snprintf(it->name, sizeof(it->name), "%s", name);
	(void)snprintf(it->version, sizeof(it->version), "%s", version);
	free(it->bytes);
	it->bytes = NULL;
	it->len = len;
	if (len > 0U) {
		it->bytes = malloc(len);
		CHECK(it->bytes != NULL);
		memcpy(it->bytes, bytes, len);
	}
	sha256_bytes_hex(bytes != NULL ? bytes : "", len, it->sha256);
	it->gone = 0;

	if (db != NULL) {
		memset(&ci, 0, sizeof(ci));
		ci.kind = CL_FILE;
		ci.parent = (char *)parent;
		ci.name = (char *)name;
		ci.version = (char *)version;
		ci.size = (uint64_t)len;
		json = NULL;
		json_len = 0U;
		CHECK(cl_item_store(&ci, &json, &json_len) == 0);
		ibuf = NULL;
		ilen = 0U;
		CHECK(ol_sync_format_item('L', 1U, json, json_len, &ibuf, &ilen) == 0);
		free(json);
		CHECK(ol_key(ikey, sizeof(ikey), "drive", id) == 0);
		batch = NULL;
		CHECK(ol_batch_new(&batch) == 0);
		CHECK(ol_batch_put(batch, ikey, ibuf, ilen) == 0);
		free(ibuf);
		CHECK(ol_db_commit(db, batch) == 0);
		ol_batch_free(batch);
	}
}

static void
srv_remove_item_db(
	struct fake_service *srv,
	struct ol_db *db,
	const char *id,
	int mark_x)
{
	struct fake_remote_item *it;
	char ikey[OL_DB_KEY_MAX + 1U];
	struct ol_batch *batch;

	it = srv_find(srv, id);
	if (it != NULL)
		it->gone = 1;
	if (db != NULL) {
		CHECK(ol_key(ikey, sizeof(ikey), "drive", id) == 0);
		batch = NULL;
		CHECK(ol_batch_new(&batch) == 0);
		if (mark_x != 0) {
			void *val;
			size_t vlen;
			int gone;

			if (ol_item_get(db, ikey, &val, &vlen, &gone) == 0) {
				unsigned char *xbuf;
				size_t xlen;

				xbuf = NULL;
				xlen = 0U;
				CHECK(ol_sync_format_item('X', 2U, val, vlen, &xbuf, &xlen) == 0);
				free(val);
				CHECK(ol_batch_put(batch, ikey, xbuf, xlen) == 0);
				free(xbuf);
			}
		} else {
			CHECK(ol_batch_delete(batch, ikey) == 0);
		}
		CHECK(ol_db_commit(db, batch) == 0);
		ol_batch_free(batch);
	}
}
#endif

static void
srv_free(
	struct fake_service *srv)
{
	size_t i;

	for (i = 0U; i < srv->count; i++)
		free(srv->items[i].bytes);
	srv->count = 0U;
}

static void
acct_lock_cb(
	void *context)
{
	struct test_acct *acct;

	acct = context;
	(void)pthread_mutex_lock(&acct->acct_lock);
}

static void
acct_unlock_cb(
	void *context)
{
	struct test_acct *acct;

	acct = context;
	(void)pthread_mutex_unlock(&acct->acct_lock);
}

static int
acct_last_cb(
	void *context,
	const char *object,
	const struct cl_write *write,
	const char *sha256,
	int *waiting,
	int *there)
{
	struct test_acct *acct;
	uint64_t after;
	struct ol_change ch;
	int found_bytes;
	int same_bytes;
	int diff_path_after;
	char *last_parent;
	char *last_name;

	acct = context;
	*waiting = 0;
	*there = 0;
	found_bytes = 0;
	same_bytes = 0;
	diff_path_after = 0;
	last_parent = NULL;
	last_name = NULL;

	after = 0ULL;
	for (;;) {
		int err;
		struct cl_edit ed;

		memset(&ch, 0, sizeof(ch));
		err = ol_queue_next(acct->queue, NULL, after, &ch);
		if (err == ENOENT)
			break;
		if (err != 0) {
			free(last_parent);
			free(last_name);
			return err;
		}
		after = ch.seq;
		if (ch.object == NULL || strcmp(ch.object, object) != 0) {
			ol_change_clear(&ch);
			continue;
		}
		*waiting = 1;
		memset(&ed, 0, sizeof(ed));
		if (ch.patch != NULL) {
			char *ptxt;
			size_t plen;

			ptxt = NULL;
			plen = 0U;
			if (ol_json_write(ch.patch, &ptxt, &plen) == 0) {
				(void)cl_edit_read(ptxt, plen, &ed);
				free(ptxt);
			}
		}
		if (ch.op == CL_MAKE || ch.op == CL_CONTENT) {
			found_bytes = 1;
			same_bytes = (strcmp(ch.payload_hash, sha256) == 0) ? 1 : 0;
			diff_path_after = 0;
			free(last_parent);
			free(last_name);
			last_parent = ed.parent != NULL ? strdup(ed.parent) : NULL;
			last_name = ed.name != NULL ? strdup(ed.name) : NULL;
		} else {
			if (ed.parent != NULL && write->parent != NULL && strcmp(ed.parent, write->parent) != 0)
				diff_path_after = 1;
			if (ed.name != NULL && write->name != NULL && strcmp(ed.name, write->name) != 0)
				diff_path_after = 1;
		}
		cl_edit_clear(&ed);
		ol_change_clear(&ch);
	}
	if (found_bytes != 0 && same_bytes != 0 && diff_path_after == 0) {
		if (last_parent != NULL && write->parent != NULL && strcmp(last_parent, write->parent) != 0)
			*there = 0;
		else if (last_name != NULL && write->name != NULL && strcmp(last_name, write->name) != 0)
			*there = 0;
		else
			*there = 1;
	}
	free(last_parent);
	free(last_name);
	return 0;
}

static int
acct_add_cb(
	void *context,
	const char *object,
	const struct cl_edit *edit,
	const char *base,
	const char *uuid,
	uint64_t size,
	const char *sha256)
{
	struct test_acct *acct;
	char *text;
	size_t len;
	struct mj_value *patch;
	struct ol_change ch;
	uint64_t seq;
	int err;

	acct = context;
	if (acct->fail_add_once != 0) {
		acct->fail_add_once = 0;
		return acct->fail_add_errno != 0 ? acct->fail_add_errno : ENOSPC;
	}

	text = NULL;
	len = 0U;
	err = cl_edit_store(edit, &text, &len);
	if (err != 0)
		return err;
	patch = NULL;
	err = ol_json_parse(text, len, &patch);
	free(text);
	if (err != 0)
		return err;

	memset(&ch, 0, sizeof(ch));
	(void)snprintf(ch.uuid, sizeof(ch.uuid), "%s", uuid);
	ch.object = (char *)object;
	ch.op = edit->op;
	ch.patch = patch;
	ch.base = (char *)(base != NULL ? base : "");
	ch.payload = (char *)uuid;
	ch.payload_size = size;
	memcpy(ch.payload_hash, sha256, 65U);
	seq = 0ULL;
	err = ol_queue_add(acct->queue, &ch, &seq);
	mj_free(patch);
	return err;
}

static void
acct_hash_cb(
	int descriptor,
	uint64_t size,
	struct ol_cancel *cancel,
	char version[513],
	char sha256[65],
	int *error)
{
	test_hash_fd_cb(descriptor, size, cancel, version, sha256, error);
}

static unsigned
qops_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;
	return OL_HOW_REPEAT | OL_HOW_JOINS;
}

static void
qops_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct test_acct *acct;
	struct cl_edit ed;
	char *ptxt;
	size_t plen;
	char pay_path[PATH_MAX];
	unsigned char *bytes;
	size_t blen;
	int fd;
	struct fake_remote_item *rit;
	char ver[64];
	char ikey[OL_DB_KEY_MAX + 1U];
	struct cl_item ci;
	char *json;
	size_t json_len;

	(void)item;
	(void)length;
	acct = context;
	memset(&ed, 0, sizeof(ed));
	if (change->patch != NULL) {
		ptxt = NULL;
		plen = 0U;
		CHECK(ol_json_write(change->patch, &ptxt, &plen) == 0);
		CHECK(cl_edit_read(ptxt, plen, &ed) == 0);
		free(ptxt);
	}

	bytes = NULL;
	blen = (size_t)change->payload_size;
	if (change->payload != NULL && change->payload[0] != '\0') {
		(void)snprintf(pay_path, sizeof(pay_path), "%s/payload/%s", acct->root, change->payload);
		fd = open(pay_path, O_RDONLY | O_CLOEXEC);
		CHECK(fd >= 0);
		if (blen > 0U) {
			size_t got_tot;

			bytes = malloc(blen);
			CHECK(bytes != NULL);
			got_tot = 0U;
			while (got_tot < blen) {
				ssize_t g;

				g = read(fd, bytes + got_tot, blen - got_tot);
				CHECK(g > 0);
				got_tot += (size_t)g;
			}
		}
		(void)close(fd);
	}

	rit = srv_find(acct->srv, change->object);
	if (rit == NULL) {
		CHECK(acct->srv->count < 512U);
		rit = &acct->srv->items[acct->srv->count++];
		memset(rit, 0, sizeof(*rit));
		(void)snprintf(rit->id, sizeof(rit->id), "%s", change->object);
		(void)snprintf(rit->parent, sizeof(rit->parent), "%s", ed.parent != NULL ? ed.parent : "root");
		(void)snprintf(rit->name, sizeof(rit->name), "%s", ed.name != NULL ? ed.name : "file");
	} else {
		if (ed.parent != NULL && ed.parent[0] != '\0')
			(void)snprintf(rit->parent, sizeof(rit->parent), "%s", ed.parent);
		if (ed.name != NULL && ed.name[0] != '\0')
			(void)snprintf(rit->name, sizeof(rit->name), "%s", ed.name);
	}
	free(rit->bytes);
	rit->bytes = bytes;
	rit->len = blen;
	sha256_bytes_hex(bytes != NULL ? bytes : (const unsigned char *)"", blen, rit->sha256);
	acct->srv->next_ver++;
	(void)snprintf(ver, sizeof(ver), "%s", ed.version != NULL && ed.version[0] != '\0' ? ed.version : "v1");
	(void)snprintf(rit->version, sizeof(rit->version), "%s", ver);
	rit->gone = 0;

	memset(&ci, 0, sizeof(ci));
	ci.kind = CL_FILE;
	ci.parent = rit->parent;
	ci.name = rit->name;
	ci.version = rit->version;
	ci.size = (uint64_t)blen;
	json = NULL;
	json_len = 0U;
	CHECK(cl_item_store(&ci, &json, &json_len) == 0);
	CHECK(ol_key(ikey, sizeof(ikey), "drive", rit->id) == 0);
	settle->key = strdup(ikey);
	settle->value = json;
	settle->length = json_len;
	settle->gone = 0;

	cl_edit_clear(&ed);
	outcome->kind = OL_DONE;
}

static unsigned
qops_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	outcome->kind = OL_DONE;
	return OL_PROBE_CANNOT_TELL;
}

static void
qops_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	settle->gone = 1;
	outcome->kind = OL_DONE;
}

static int
qops_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	(void)context;
	(void)change;
	(void)settle;
	return 0;
}

static unsigned
qops_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	outcome->kind = OL_DONE;
	return OL_CONFLICT_BLOCK;
}

static int
qops_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	struct cl_edit ed_early;
	struct cl_edit ed_late;
	char *t1;
	size_t l1;
	char *t2;
	size_t l2;
	char *merged;
	size_t mlen;
	struct mj_value *patch;

	(void)context;
	memset(&ed_early, 0, sizeof(ed_early));
	memset(&ed_late, 0, sizeof(ed_late));
	if (earlier->patch != NULL) {
		t1 = NULL;
		l1 = 0U;
		CHECK(ol_json_write(earlier->patch, &t1, &l1) == 0);
		CHECK(cl_edit_read(t1, l1, &ed_early) == 0);
		free(t1);
	}
	if (later->patch != NULL) {
		t2 = NULL;
		l2 = 0U;
		CHECK(ol_json_write(later->patch, &t2, &l2) == 0);
		CHECK(cl_edit_read(t2, l2, &ed_late) == 0);
		free(t2);
	}
	if (ed_late.version != NULL) {
		free(ed_early.version);
		ed_early.version = strdup(ed_late.version);
	}
	if (ed_late.parent != NULL) {
		free(ed_early.parent);
		ed_early.parent = strdup(ed_late.parent);
	}
	if (ed_late.name != NULL) {
		free(ed_early.name);
		ed_early.name = strdup(ed_late.name);
	}
	ed_early.modified = ed_late.modified;
	merged = NULL;
	mlen = 0U;
	CHECK(cl_edit_store(&ed_early, &merged, &mlen) == 0);
	patch = NULL;
	CHECK(ol_json_parse(merged, mlen, &patch) == 0);
	free(merged);
	mj_free(earlier->patch);
	earlier->patch = patch;
	free(earlier->payload);
	earlier->payload = later->payload != NULL ? strdup(later->payload) : NULL;
	earlier->payload_size = later->payload_size;
	memcpy(earlier->payload_hash, later->payload_hash, 65U);
	cl_edit_clear(&ed_early);
	cl_edit_clear(&ed_late);
	return 1;
}

static void
acct_open(
	struct test_acct *acct,
	const char *dir,
	struct fake_service *srv,
	const char *boot,
	unsigned damaged)
{
	struct ol_queue_ops qops;
	struct cl_store_options sopts;
	unsigned db_dmg;

	memset(acct, 0, sizeof(*acct));
	(void)snprintf(acct->root, sizeof(acct->root), "%s", dir);
	(void)snprintf(acct->db_path, sizeof(acct->db_path), "%s/data.db", dir);
	(void)snprintf(acct->rescue_dir, sizeof(acct->rescue_dir), "%s/rescue", dir);
	if (g_shared_rescue[0] != '\0')
		(void)snprintf(acct->rescue_dir, sizeof(acct->rescue_dir), "%s", g_shared_rescue);
	(void)snprintf(acct->boot, sizeof(acct->boot), "%s", boot);
	acct->srv = srv;
	acct->damaged = damaged;
	(void)mkdir(acct->root, 0700);
	CHECK(pthread_mutex_init(&acct->acct_lock, NULL) == 0);

	db_dmg = 0U;
	CHECK(ol_db_open(acct->db_path, OL_DB_WRITE, &acct->db, &db_dmg) == 0);
	if (db_dmg != 0U)
		acct->damaged = 1U;

	memset(&qops, 0, sizeof(qops));
	qops.how = qops_how;
	qops.send = qops_send;
	qops.probe = qops_probe;
	qops.now = qops_now;
	qops.same = qops_same;
	qops.conflict = qops_conflict;
	qops.join = qops_join;
	CHECK(ol_queue_open(acct->db, acct->root, acct->damaged, &qops, acct, &acct->queue) == 0);

	memset(&sopts, 0, sizeof(sopts));
	sopts.db = acct->db;
	sopts.directory = acct->root;
	sopts.rescue = acct->rescue_dir;
	sopts.boot = acct->boot;
	sopts.damaged = acct->damaged;
	sopts.hash = acct_hash_cb;
	sopts.now = test_now_cb;
	sopts.lock = acct_lock_cb;
	sopts.unlock = acct_unlock_cb;
	sopts.last = acct_last_cb;
	sopts.add = acct_add_cb;
	sopts.context = acct;
	CHECK(cl_store_open(&sopts, &acct->store) == 0);
}

static void
acct_close(
	struct test_acct *acct)
{
	if (acct->store != NULL)
		cl_store_close(acct->store);
	if (acct->queue != NULL)
		ol_queue_close(acct->queue);
	if (acct->db != NULL)
		ol_db_close(acct->db);
	(void)pthread_mutex_destroy(&acct->acct_lock);
	acct->store = NULL;
	acct->queue = NULL;
	acct->db = NULL;
}

#ifndef TSAN_ONLY
static void
acct_run_sender(
	struct test_acct *acct)
{
	int64_t next_time;
	int again;
	int i;

	for (i = 0; i < 64; i++) {
		next_time = 0;
		again = 0;
		CHECK(ol_queue_run(acct->queue, NULL, &next_time, &again) == 0);
		if (again == 0)
			break;
	}
}
#endif

static int
restored_cb(
	void *context,
	const struct cl_write *write,
	char fresh[64],
	char name[256])
{
	int *count;

	count = context;
	(*count)++;
	(void)snprintf(fresh, 64U, "new-restored-%llu-%d", (unsigned long long)write->file, *count);
	cl_name_beside(write->name, 0, "restored", name);
	return 0;
}

static void
write_all_fd(
	int fd,
	const void *bytes,
	size_t len)
{
	size_t off;

	CHECK(lseek(fd, 0, SEEK_SET) == 0);
	CHECK(ftruncate(fd, 0) == 0);
	off = 0U;
	while (off < len) {
		ssize_t w;

		w = write(fd, (const unsigned char *)bytes + off, len - off);
		CHECK(w > 0);
		off += (size_t)w;
	}
}

#ifndef TSAN_ONLY
static int
file_matches_bytes(
	const char *path,
	const void *bytes,
	size_t len)
{
	int fd;
	struct stat st;
	unsigned char *buf;
	size_t off;
	int eq;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	if (fstat(fd, &st) != 0 || (size_t)st.st_size != len) {
		(void)close(fd);
		return 0;
	}
	if (len == 0U) {
		(void)close(fd);
		return 1;
	}
	buf = malloc(len);
	CHECK(buf != NULL);
	off = 0U;
	while (off < len) {
		ssize_t g;

		g = read(fd, buf + off, len - off);
		if (g <= 0) {
			free(buf);
			(void)close(fd);
			return 0;
		}
		off += (size_t)g;
	}
	(void)close(fd);
	eq = (memcmp(buf, bytes, len) == 0) ? 1 : 0;
	free(buf);
	return eq;
}

static int
content_exists_anywhere(
	struct test_acct *acct,
	const char *object,
	const void *bytes,
	size_t len)
{
	struct fake_remote_item *rit;
	DIR *dp;
	struct dirent *de;
	char dir_path[1024];
	char fpath[2048];
	struct cl_write w;
	int found;

	rit = srv_find(acct->srv, object);
	if (rit != NULL && rit->gone == 0 && rit->len == len &&
	    (len == 0U || memcmp(rit->bytes, bytes, len) == 0))
		return 1;

	/* Checks payload/, edit/, cache/ (for active k/w/ or k/c/), and rescue/. */
	found = 0;
	{
		const char *subdirs[3] = { "payload", "edit", "rescue" };
		int s;

		for (s = 0; s < 3 && found == 0; s++) {
			(void)snprintf(dir_path, sizeof(dir_path), "%s/%s", acct->root, subdirs[s]);
			dp = opendir(dir_path);
			if (dp == NULL)
				continue;
			while ((de = readdir(dp)) != NULL) {
				if (de->d_name[0] == '.')
					continue;
				(void)snprintf(fpath, sizeof(fpath), "%s/%s", dir_path, de->d_name);
				if (file_matches_bytes(fpath, bytes, len) != 0) {
					found = 1;
					break;
				}
			}
			(void)closedir(dp);
		}
	}
	if (found != 0)
		return 1;

	memset(&w, 0, sizeof(w));
	if (cl_store_write_of(acct->store, object, &w) == 0) {
		(void)snprintf(fpath, sizeof(fpath), "%s/cache/%016llx", acct->root, (unsigned long long)w.file);
		if (file_matches_bytes(fpath, bytes, len) != 0)
			found = 1;
		cl_write_clear(&w);
	}
	return found;
}

static size_t
count_dir_files(
	const char *dir_path)
{
	DIR *dp;
	struct dirent *de;
	size_t n;

	dp = opendir(dir_path);
	if (dp == NULL)
		return 0U;
	n = 0U;
	while ((de = readdir(dp)) != NULL) {
		if (de->d_name[0] == '.')
			continue;
		n++;
	}
	(void)closedir(dp);
	return n;
}
#endif

static void
make_fresh_dir(
	const char *base,
	const char *sub,
	char *out,
	size_t room)
{
	(void)snprintf(out, room, "%s/%s", base, sub);
	(void)mkdir(out, 0700);
}

#ifndef TSAN_ONLY
static void
run_forked_kill(
	const char *stop_tag,
	int stop_skip,
	void (*fn)(void *ctx),
	void *ctx)
{
	pid_t pid;
	int status;

	pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		reset_all_hooks();
		(void)snprintf(g_stop_tag, sizeof(g_stop_tag), "%s", stop_tag);
		g_stop_skip = stop_skip;
		fn(ctx);
		_exit(0);
	}
	CHECK(waitpid(pid, &status, 0) == pid);
	CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
}

struct crash_step_ctx {
	char dir[512];
	const char *boot;
	struct fake_service srv;
	uint64_t file_num;
	unsigned char bytes[64];
	size_t len;
};

static void
child_create_fn(
	void *arg)
{
	struct crash_step_ctx *c;
	struct test_acct acct;
	int fd;
	struct cl_write w;

	c = arg;
	acct_open(&acct, c->dir, &c->srv, c->boot, 0U);
	CHECK(cl_store_recover(acct.store, restored_cb, &fd) == 0);
	fd = -1;
	memset(&w, 0, sizeof(w));
	CHECK(cl_store_create(acct.store, "new-c1", "root", "doc.txt", &fd, &w) == 0);
	write_all_fd(fd, c->bytes, c->len);
	(void)close(fd);
	cl_write_clear(&w);
	acct_close(&acct);
}

static void
child_modify_fn(
	void *arg)
{
	struct crash_step_ctx *c;
	struct test_acct acct;
	struct cl_copy copy;
	struct cl_write as;
	struct cl_write w;
	int fd;
	char path[PATH_MAX];

	c = arg;
	acct_open(&acct, c->dir, &c->srv, c->boot, 0U);
	memset(&copy, 0, sizeof(copy));
	CHECK(cl_store_copy(acct.store, "obj-m1", &copy) == 0);
	memset(&as, 0, sizeof(as));
	as.file = copy.file;
	as.object = "obj-m1";
	as.base = "v1";
	memcpy(as.base_sha256, copy.sha256, 65U);
	as.parent = "root";
	as.name = "m1.txt";
	as.modified = -1;
	memset(&w, 0, sizeof(w));
	CHECK(cl_store_modify(acct.store, &as, &w) == 0);
	(void)snprintf(path, sizeof(path), "%s/edit/%016llx", c->dir, (unsigned long long)w.file);
	fd = open(path, O_RDWR | O_CLOEXEC);
	CHECK(fd >= 0);
	write_all_fd(fd, c->bytes, c->len);
	(void)close(fd);
	cl_write_clear(&w);
	cl_copy_clear(&copy);
	acct_close(&acct);
}

static void
child_finish_fn(
	void *arg)
{
	struct crash_step_ctx *c;
	struct test_acct acct;
	struct cl_store_result res;

	c = arg;
	acct_open(&acct, c->dir, &c->srv, c->boot, 0U);
	memset(&res, 0, sizeof(res));
	(void)cl_store_finish(acct.store, c->file_num, 0, NULL, &res);
	acct_close(&acct);
}

/* Test 1: all rows of operation tables and recover table x stop points x boot same/diff. */
static void
test_crash_tables(
	const char *base)
{
	const char *create_stops[3] = {
		"create_after_file", "create_after_dir_fsync", "create_after_commit"
	};
	const char *modify_stops[7] = {
		"modify_before_fsync", "modify_after_fsync", "modify_before_commit",
		"modify_after_commit", "modify_before_rename", "modify_after_rename",
		"modify_after_edit_fsync"
	};
	const char *finish_stops[9] = {
		"finish_before_fsync", "finish_before_hash", "finish_after_hash",
		"finish_before_link", "finish_after_link", "finish_after_payload_fsync",
		"finish_before_add", "finish_after_add", "finish_before_commit"
	};
	const char *finish_post_commit_stops[3] = {
		"finish_after_commit", "finish_before_rename", "finish_after_rename"
	};
	size_t s;
	int same_boot;
	char dir[512];

	/* Tests create and modify stop points with both same and different boot. */
	for (same_boot = 0; same_boot < 2; same_boot++) {
		const char *next_boot;

		next_boot = same_boot != 0 ? "boot1" : "boot2";
		for (s = 0U; s < 3U; s++) {
			struct crash_step_ctx ctx;
			struct test_acct acct;
			int rcnt;
			uint64_t uf;
			struct cl_store_result res;
			char sub[64];

			memset(&ctx, 0, sizeof(ctx));
			(void)snprintf(sub, sizeof(sub), "c1_%d_%zu", same_boot, s);
			make_fresh_dir(base, sub, ctx.dir, sizeof(ctx.dir));
			ctx.boot = "boot1";
			memcpy(ctx.bytes, "created-payload", 15U);
			ctx.len = 15U;
			run_forked_kill(create_stops[s], 0, child_create_fn, &ctx);

			acct_open(&acct, ctx.dir, &ctx.srv, next_boot, 0U);
			rcnt = 0;
			CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
			CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
			if (s < 2U) {
				CHECK(cl_store_unfinished(acct.store, &uf) == ENOENT);
			} else {
				CHECK(cl_store_unfinished(acct.store, &uf) == 0);
				CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == 0);
			}
			acct_close(&acct);
		}

		for (s = 0U; s < 7U; s++) {
			struct crash_step_ctx ctx;
			struct test_acct acct;
			int fd;
			struct cl_copy copy;
			struct cl_ranges rng;
			char ver[513], sha[65];
			int rcnt;
			uint64_t uf;
			struct cl_store_result res;
			char sub[64];

			memset(&ctx, 0, sizeof(ctx));
			(void)snprintf(sub, sizeof(sub), "m1_%d_%zu", same_boot, s);
			make_fresh_dir(base, sub, ctx.dir, sizeof(ctx.dir));
			ctx.boot = "boot1";
			memcpy(ctx.bytes, "modified-payload-bytes", 22U);
			ctx.len = 22U;

			acct_open(&acct, ctx.dir, &ctx.srv, "boot1", 0U);
			compute_hashes_buf("original-bytes", 14U, ver, sha);
			srv_put_item(&ctx.srv, acct.db, "obj-m1", "root", "m1.txt", ver, "original-bytes", 14U);
			fd = -1;
			memset(&copy, 0, sizeof(copy));
			CHECK(cl_store_new_copy(acct.store, "obj-m1", ver, 14U, &fd, &copy) == 0);
			write_all_fd(fd, "original-bytes", 14U);
			(void)close(fd);
			memset(&rng, 0, sizeof(rng));
			rng.whole = 1U;
			CHECK(cl_store_filled(acct.store, "obj-m1", copy.file, &rng, sha) == 0);
			cl_copy_clear(&copy);
			acct_close(&acct);

			run_forked_kill(modify_stops[s], 0, child_modify_fn, &ctx);

			acct_open(&acct, ctx.dir, &ctx.srv, next_boot, 0U);
			rcnt = 0;
			CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
			if (s < 3U) {
				CHECK(cl_store_unfinished(acct.store, &uf) == ENOENT);
				CHECK(cl_store_copy(acct.store, "obj-m1", &copy) == 0);
				cl_copy_clear(&copy);
			} else if (s == 3U || s == 4U) {
				/* k/w committed, file still in cache/ -> recover row 1 drops k/w. */
				CHECK(cl_store_unfinished(acct.store, &uf) == ENOENT);
			} else {
				CHECK(cl_store_unfinished(acct.store, &uf) == 0);
				if (same_boot == 0)
					CHECK(rcnt == 1);
				else
					CHECK(rcnt == 0);
				CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == 0);
				CHECK(res.unchanged == 1);
				acct_run_sender(&acct);
				CHECK(content_exists_anywhere(&acct, "obj-m1", "original-bytes", 14U) != 0);
			}
			acct_close(&acct);
			srv_free(&ctx.srv);
		}
	}

	/* Tests all finish stop points (before and after commit). */
	for (s = 0U; s < 12U; s++) {
		struct crash_step_ctx ctx;
		struct test_acct acct;
		int fd;
		struct cl_write w;
		uint64_t uf;
		int rcnt;
		struct cl_store_result res;
		const char *tag;
		char sub[64];

		memset(&ctx, 0, sizeof(ctx));
		(void)snprintf(sub, sizeof(sub), "f1_%zu", s);
		make_fresh_dir(base, sub, ctx.dir, sizeof(ctx.dir));
		ctx.boot = "boot1";
		tag = s < 9U ? finish_stops[s] : finish_post_commit_stops[s - 9U];

		acct_open(&acct, ctx.dir, &ctx.srv, "boot1", 0U);
		fd = -1;
		memset(&w, 0, sizeof(w));
		CHECK(cl_store_create(acct.store, "new-f1", "root", "f1.txt", &fd, &w) == 0);
		write_all_fd(fd, "finish-bytes-content", 20U);
		(void)close(fd);
		ctx.file_num = w.file;
		cl_write_clear(&w);
		acct_close(&acct);

		run_forked_kill(tag, 0, child_finish_fn, &ctx);

		acct_open(&acct, ctx.dir, &ctx.srv, "boot1", 0U);
		rcnt = 0;
		CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
		if (s < 9U) {
			CHECK(cl_store_unfinished(acct.store, &uf) == 0);
			CHECK(uf == ctx.file_num);
			CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == 0);
		} else {
			/* Committed step 6: recover moves edit/<n> to cache/<n> if still in edit/. */
			struct cl_copy copy;

			CHECK(cl_store_unfinished(acct.store, &uf) == ENOENT);
			CHECK(cl_store_copy(acct.store, "new-f1", &copy) == 0);
			CHECK(copy.file == ctx.file_num);
			cl_copy_clear(&copy);
		}
		acct_run_sender(&acct);
		CHECK(content_exists_anywhere(&acct, "new-f1", "finish-bytes-content", 20U) != 0);
		acct_close(&acct);
		srv_free(&ctx.srv);
	}

	/* Tests recover rows 1-8 directly: missing, duplicate k/w, st_nlink>1, size 0, etc. */
	make_fresh_dir(base, "rec_rows", dir, sizeof(dir));
	{
		struct fake_service srv;
		struct test_acct acct;
		int fd1, fd2, fd3, fd4, fd5, fd6;
		struct cl_write w1, w2, w3, w4, w5, w6;
		char p[PATH_MAX];
		char payp[PATH_MAX];
		int rcnt;
		uint64_t uf;
		int found_w3 = 0, found_w4 = 0, found_w6 = 0;
		struct cl_write check_w;

		memset(&srv, 0, sizeof(srv));
		acct_open(&acct, dir, &srv, "bootA", 0U);
		/* Row 2: k/w with no file in edit/ or cache/. */
		CHECK(cl_store_create(acct.store, "obj-r2", "root", "r2.txt", &fd1, &w1) == 0);
		(void)close(fd1);
		(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, (unsigned long long)w1.file);
		CHECK(unlink(p) == 0);

		/* Row 3: two k/w for same object (via raw DB write) -> smaller becomes restored. */
		CHECK(cl_store_create(acct.store, "obj-r3", "root", "r3.txt", &fd2, &w2) == 0);
		write_all_fd(fd2, "smaller", 7U);
		(void)close(fd2);
		{
			struct cl_write wdup;
			char *json;
			size_t jlen;
			char kw[64];
			struct ol_batch *b;

			memset(&wdup, 0, sizeof(wdup));
			wdup.file = w2.file + 100ULL;
			wdup.object = "obj-r3";
			(void)snprintf(wdup.boot, sizeof(wdup.boot), "bootA");
			wdup.base = "";
			wdup.parent = "root";
			wdup.name = "r3.txt";
			wdup.modified = -1;
			(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, (unsigned long long)wdup.file);
			fd3 = open(p, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
			CHECK(fd3 >= 0);
			write_all_fd(fd3, "larger", 6U);
			(void)close(fd3);
			CHECK(cl_write_store(&wdup, &json, &jlen) == 0);
			(void)snprintf(kw, sizeof(kw), "k/w/%020llu", (unsigned long long)wdup.file);
			CHECK(ol_batch_new(&b) == 0);
			CHECK(ol_batch_put(b, kw, json, jlen) == 0);
			free(json);
			CHECK(ol_db_commit(acct.db, b) == 0);
			ol_batch_free(b);
			w3 = wdup;
			w3.object = strdup("obj-r3");
		}

		/* Row 4: st_nlink > 1 -> kept even with diff boot and base. */
		CHECK(cl_store_create(acct.store, "obj-r4", "root", "r4.txt", &fd4, &w4) == 0);
		write_all_fd(fd4, "linked", 6U);
		(void)close(fd4);
		(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, (unsigned long long)w4.file);
		(void)snprintf(payp, sizeof(payp), "%s/payload/00000000-0000-4000-8000-000000000001", dir);
		CHECK(link(p, payp) == 0);

		/* Row 5: size 0 with base -> deleted. */
		{
			struct cl_copy copy;
			struct cl_write as;
			int tfd;

			CHECK(cl_store_new_copy(acct.store, "obj-r5", "v1", 5U, &tfd, &copy) == 0);
			write_all_fd(tfd, "hello", 5U);
			(void)close(tfd);
			memset(&as, 0, sizeof(as));
			as.object = "obj-r5";
			as.base = "v1";
			as.parent = "root";
			as.name = "r5.txt";
			as.modified = -1;
			CHECK(cl_store_truncate(acct.store, &as, &fd5, &w5) == 0);
			(void)close(fd5);
			cl_copy_clear(&copy);
		}

		/* Row 7: diff boot, base empty, replaces empty -> kept. */
		CHECK(cl_store_create(acct.store, "obj-r7", "root", "r7.txt", &fd6, &w6) == 0);
		write_all_fd(fd6, "brandnew", 8U);
		(void)close(fd6);
		acct_close(&acct);

		/* Reopen with diff bootB and run recover twice. */
		acct_open(&acct, dir, &srv, "bootB", 0U);
		rcnt = 0;
		CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
		CHECK(rcnt == 1);
		CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
		CHECK(rcnt == 1);

		/* Row 2 and Row 5 deleted. */
		CHECK(cl_store_write(acct.store, w1.file, &check_w) == ENOENT);
		CHECK(cl_store_write(acct.store, w5.file, &check_w) == ENOENT);
		/* Row 3 smaller converted to restored. */
		CHECK(cl_store_write(acct.store, w2.file, &check_w) == 0);
		CHECK(strncmp(check_w.object, "new-restored-", 13U) == 0);
		cl_write_clear(&check_w);

		while (cl_store_unfinished(acct.store, &uf) == 0) {
			if (uf == w3.file)
				found_w3 = 1;
			if (uf == w4.file)
				found_w4 = 1;
			if (uf == w6.file)
				found_w6 = 1;
		}
		CHECK(found_w3 != 0 && found_w4 != 0 && found_w6 != 0);

		cl_write_clear(&w1);
		cl_write_clear(&w2);
		free(w3.object);
		cl_write_clear(&w4);
		cl_write_clear(&w5);
		cl_write_clear(&w6);
		acct_close(&acct);
		srv_free(&srv);
	}
}

/* Test 2: ENOSPC/EIO at every step, modify retry + kill, add failure -> append -> finish. */
static void
test_no_space_at_each_step(
	const char *base)
{
	char dir[512];
	struct fake_service srv;
	struct test_acct acct;
	int fd;
	struct cl_copy copy;
	struct cl_ranges rng;
	struct cl_write as;
	struct cl_write w;
	struct cl_store_result res;
	char ver[513], sha[65];
	int shared;
	int rcnt;
	uint64_t uf;

	make_fresh_dir(base, "nospace1", dir, sizeof(dir));
	memset(&srv, 0, sizeof(srv));
	acct_open(&acct, dir, &srv, "boot1", 0U);
	compute_hashes_buf("init", 4U, ver, sha);
	srv_put_item(&srv, acct.db, "obj-ns1", "root", "ns1.txt", ver, "init", 4U);
	CHECK(cl_store_new_copy(acct.store, "obj-ns1", ver, 4U, &fd, &copy) == 0);
	write_all_fd(fd, "init", 4U);
	(void)close(fd);
	memset(&rng, 0, sizeof(rng));
	rng.whole = 1U;
	CHECK(cl_store_filled(acct.store, "obj-ns1", copy.file, &rng, sha) == 0);

	/* Fails modify on fsync, then commit, then rename -> retry succeeds -> write -> kill -> reopen. */
	memset(&as, 0, sizeof(as));
	as.file = copy.file;
	as.object = "obj-ns1";
	as.base = ver;
	memcpy(as.base_sha256, sha, 65U);
	as.parent = "root";
	as.name = "ns1.txt";
	as.modified = -1;

	g_hook_fsync_fail = 1;
	g_hook_fsync_errno = EIO;
	CHECK(cl_store_modify(acct.store, &as, &w) == EIO);

	g_hook_db_pwrite_fail = 1;
	g_hook_db_pwrite_errno = ENOSPC;
	CHECK(cl_store_modify(acct.store, &as, &w) == ENOSPC);

	/* Now commit succeeds, rename fails with ENOSPC -> k/w remains in cache/. */
	g_hook_rename_fail = 1;
	g_hook_rename_errno = ENOSPC;
	CHECK(cl_store_modify(acct.store, &as, &w) == ENOSPC);

	/* Opening write or finishing while file is still in cache/ completes the move. */
	fd = -1;
	shared = 0;
	CHECK(cl_store_open_write(acct.store, copy.file, &fd, &shared) == 0);
	CHECK(shared == 0);
	write_all_fd(fd, "after-retry-write", 17U);
	(void)close(fd);

	/* Second modify call sees move already done, preserves base. */
	memset(&w, 0, sizeof(w));
	CHECK(cl_store_modify(acct.store, &as, &w) == 0);
	CHECK(strcmp(w.base, ver) == 0);
	cl_write_clear(&w);
	acct_close(&acct);

	/* Reopen with same boot -> recover -> finish -> delivers. */
	acct_open(&acct, dir, &srv, "boot1", 0U);
	rcnt = 0;
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
	CHECK(cl_store_unfinished(acct.store, &uf) == 0);
	CHECK(uf == copy.file);
	acct.fail_add_once = 1;
	acct.fail_add_errno = ENOSPC;
	memset(&res, 0, sizeof(res));
	CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == ENOSPC);

	/* Appends to same file after add failure, then finishes -> only final bytes delivered. */
	fd = -1;
	shared = 0;
	CHECK(cl_store_open_write(acct.store, uf, &fd, &shared) == 0);
	CHECK(shared == 0);
	write_all_fd(fd, "final-appended-bytes", 20U);
	(void)close(fd);

	/* Tests finish failures at link, payload fsync, commit, rename. */
	g_hook_link_fail = 1;
	g_hook_link_errno = ENOSPC;
	CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == ENOSPC);

	g_hook_fsync_fail = 1;
	g_hook_fsync_skip = 1; /* skip fd fsync, fail payload dir fsync */
	g_hook_fsync_errno = EIO;
	CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == EIO);

	g_hook_db_pwrite_fail = 1;
	g_hook_db_pwrite_skip = 1; /* skip queue add commit, fail step 6 commit */
	g_hook_db_pwrite_errno = ENOSPC;
	CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == ENOSPC);

	/* Retrying finish now hits step 4 there==1 and completes step 6. */
	CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == 0);
	acct_run_sender(&acct);
	CHECK(content_exists_anywhere(&acct, "obj-ns1", "final-appended-bytes", 20U) != 0);

	cl_copy_clear(&copy);
	acct_close(&acct);
	srv_free(&srv);
}

/* Test 3: same_mark_other_bytes with all 3 QuickXorHash twin pairs. */
static void
test_same_mark_other_bytes(
	const char *base)
{
	char dir[512];
	struct fake_service srv;
	struct test_acct acct;
	unsigned char *pair_a[3];
	unsigned char *pair_b[3];
	size_t pair_len[3];
	size_t i;
	int t;

	/* Twin 1: 100 x 32-byte table rows. */
	pair_len[0] = 3200U;
	pair_a[0] = malloc(3200U);
	pair_b[0] = malloc(3200U);
	for (i = 0U; i < 100U; i++) {
		char line[64];

		(void)snprintf(line, sizeof(line), "%05zu item-row-%-14zu 0\n", i, i);
		memcpy(pair_a[0] + i * 32U, line, 32U);
	}
	memcpy(pair_b[0], pair_a[0], 3200U);
	pair_b[0][10U * 32U + 30U] = '1';
	pair_b[0][15U * 32U + 30U] = '1';

	/* Twin 2: 50 x 80-byte lines swapped. */
	pair_len[1] = 4000U;
	pair_a[1] = malloc(4000U);
	pair_b[1] = malloc(4000U);
	for (i = 0U; i < 50U; i++) {
		char line[96];

		(void)snprintf(line, sizeof(line), "line %04zu content value %-54zu\n", i, i * 3U);
		memcpy(pair_a[1] + i * 80U, line, 80U);
	}
	memcpy(pair_b[1], pair_a[1], 4000U);
	memcpy(pair_b[1] + 7U * 80U, pair_a[1] + 9U * 80U, 80U);
	memcpy(pair_b[1] + 9U * 80U, pair_a[1] + 7U * 80U, 80U);

	/* Twin 3: 1 MiB zero buffer vs identical 4 KiB at 65536 and 86016. */
	pair_len[2] = 1048576U;
	pair_a[2] = calloc(1048576U, 1U);
	pair_b[2] = calloc(1048576U, 1U);
	for (i = 0U; i < 4096U; i++) {
		pair_b[2][65536U + i] = (uint8_t)((i * 7U + 3U) & 0xffU);
		pair_b[2][86016U + i] = (uint8_t)((i * 7U + 3U) & 0xffU);
	}

	make_fresh_dir(base, "twins", dir, sizeof(dir));
	memset(&srv, 0, sizeof(srv));
	acct_open(&acct, dir, &srv, "boot1", 0U);
	CHECK(cl_store_recover(acct.store, restored_cb, &t) == 0);

	for (t = 0; t < 3; t++) {
		char obj[64];
		char ver_a[513], sha_a[65], ver_b[513], sha_b[65];
		int fd;
		struct cl_copy copy;
		struct cl_ranges rng;
		struct cl_write as, w;
		struct cl_store_result res;
		char path[PATH_MAX];

		compute_hashes_buf(pair_a[t], pair_len[t], ver_a, sha_a);
		compute_hashes_buf(pair_b[t], pair_len[t], ver_b, sha_b);
		CHECK(strcmp(ver_a, ver_b) == 0);
		CHECK(strcmp(sha_a, sha_b) != 0);

		(void)snprintf(obj, sizeof(obj), "twin-%d", t);
		srv_put_item(&srv, acct.db, obj, "root", "twin.bin", ver_a, pair_a[t], pair_len[t]);
		CHECK(cl_store_new_copy(acct.store, obj, ver_a, pair_len[t], &fd, &copy) == 0);
		write_all_fd(fd, pair_a[t], pair_len[t]);
		(void)close(fd);
		memset(&rng, 0, sizeof(rng));
		rng.whole = 1U;
		CHECK(cl_store_filled(acct.store, obj, copy.file, &rng, sha_a) == 0);

		/* Overwrites with twin B -> must add 1 change even though QuickXorHash matches. */
		memset(&as, 0, sizeof(as));
		as.file = copy.file;
		as.object = obj;
		as.base = ver_a;
		memcpy(as.base_sha256, sha_a, 65U);
		as.parent = "root";
		as.name = "twin.bin";
		as.modified = -1;
		CHECK(cl_store_modify(acct.store, &as, &w) == 0);
		(void)snprintf(path, sizeof(path), "%s/edit/%016llx", dir, (unsigned long long)w.file);
		fd = open(path, O_RDWR | O_CLOEXEC);
		CHECK(fd >= 0);
		write_all_fd(fd, pair_b[t], pair_len[t]);
		(void)close(fd);
		CHECK(cl_store_finish(acct.store, w.file, 0, NULL, &res) == 0);
		CHECK(res.unchanged == 0 && res.made != 0);
		cl_write_clear(&w);
		cl_copy_clear(&copy);
		acct_run_sender(&acct);
		CHECK(content_exists_anywhere(&acct, obj, pair_b[t], pair_len[t]) != 0);

		/* Switches back to twin A -> must add 1 change again. */
		CHECK(cl_store_copy(acct.store, obj, &copy) == 0);
		as.file = copy.file;
		as.base = ver_b;
		memcpy(as.base_sha256, sha_b, 65U);
		CHECK(cl_store_modify(acct.store, &as, &w) == 0);
		(void)snprintf(path, sizeof(path), "%s/edit/%016llx", dir, (unsigned long long)w.file);
		fd = open(path, O_RDWR | O_CLOEXEC);
		CHECK(fd >= 0);
		write_all_fd(fd, pair_a[t], pair_len[t]);
		(void)close(fd);
		CHECK(cl_store_finish(acct.store, w.file, 0, NULL, &res) == 0);
		CHECK(res.unchanged == 0 && res.made != 0);
		cl_write_clear(&w);
		cl_copy_clear(&copy);
		acct_run_sender(&acct);
		CHECK(content_exists_anywhere(&acct, obj, pair_a[t], pair_len[t]) != 0);

		/* Overwrites with identical twin A -> unchanged, 0 changes added. */
		CHECK(cl_store_copy(acct.store, obj, &copy) == 0);
		as.file = copy.file;
		as.base = ver_a;
		memcpy(as.base_sha256, sha_a, 65U);
		CHECK(cl_store_modify(acct.store, &as, &w) == 0);
		CHECK(cl_store_finish(acct.store, w.file, 0, NULL, &res) == 0);
		CHECK(res.unchanged == 1 && res.made == 0);
		cl_write_clear(&w);
		cl_copy_clear(&copy);
	}

	acct_close(&acct);
	srv_free(&srv);
	for (t = 0; t < 3; t++) {
		free(pair_a[t]);
		free(pair_b[t]);
	}
}

/* Test 4: two_writers (a)-(d). */
static void
test_two_writers(
	const char *base)
{
	char dir[512];
	struct fake_service srv;
	struct test_acct acct;
	int fd_x, fd_y;
	struct cl_copy copy_x, copy_y;
	struct cl_ranges rng;
	struct cl_write as_x, as_y, w_x, w_y;
	struct cl_store_result res;
	char ver[513], sha[65], p[PATH_MAX];
	int rcnt;

	/* (a) Old X and new Y on same object -> EEXIST on same obj, 0 on new-other; both survive. */
	make_fresh_dir(base, "tw_a", dir, sizeof(dir));
	memset(&srv, 0, sizeof(srv));
	acct_open(&acct, dir, &srv, "boot1", 0U);
	rcnt = 0;
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);

	compute_hashes_buf("old-v1", 6U, ver, sha);
	srv_put_item(&srv, acct.db, "obj-a", "root", "a.txt", ver, "old-v1", 6U);
	CHECK(cl_store_new_copy(acct.store, "obj-a", ver, 6U, &fd_x, &copy_x) == 0);
	write_all_fd(fd_x, "old-v1", 6U);
	(void)close(fd_x);
	rng.count = 0U;
	rng.list = NULL;
	rng.whole = 1U;
	CHECK(cl_store_filled(acct.store, "obj-a", copy_x.file, &rng, sha) == 0);
	cl_store_hold(acct.store, copy_x.file, 1);

	CHECK(cl_store_new_copy(acct.store, "obj-a", ver, 6U, &fd_y, &copy_y) == 0);
	write_all_fd(fd_y, "old-v1", 6U);
	(void)close(fd_y);
	CHECK(cl_store_filled(acct.store, "obj-a", copy_y.file, &rng, sha) == 0);

	memset(&as_y, 0, sizeof(as_y));
	as_y.file = copy_y.file;
	as_y.object = "obj-a";
	as_y.base = ver;
	memcpy(as_y.base_sha256, sha, 65U);
	as_y.parent = "root";
	as_y.name = "a.txt";
	as_y.modified = -1;
	CHECK(cl_store_modify(acct.store, &as_y, &w_y) == 0);
	(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, (unsigned long long)w_y.file);
	fd_y = open(p, O_RDWR | O_CLOEXEC);
	CHECK(fd_y >= 0);
	write_all_fd(fd_y, "bytes-Y", 7U);
	(void)close(fd_y);

	memset(&as_x, 0, sizeof(as_x));
	as_x.file = copy_x.file;
	as_x.object = "obj-a";
	as_x.base = ver;
	memcpy(as_x.base_sha256, sha, 65U);
	as_x.parent = "root";
	as_x.name = "a.txt";
	as_x.modified = -1;
	CHECK(cl_store_modify(acct.store, &as_x, &w_x) == EEXIST);

	as_x.object = "new-conflict-x";
	as_x.base = "";
	as_x.name = "a (conflict).txt";
	CHECK(cl_store_modify(acct.store, &as_x, &w_x) == 0);
	cl_store_hold(acct.store, copy_x.file, 0);
	(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, (unsigned long long)w_x.file);
	fd_x = open(p, O_RDWR | O_CLOEXEC);
	CHECK(fd_x >= 0);
	write_all_fd(fd_x, "bytes-X", 7U);
	(void)close(fd_x);

	CHECK(cl_store_finish(acct.store, w_x.file, 0, NULL, &res) == 0);
	CHECK(cl_store_finish(acct.store, w_y.file, 0, NULL, &res) == 0);
	acct_run_sender(&acct);
	CHECK(content_exists_anywhere(&acct, "new-conflict-x", "bytes-X", 7U) != 0);
	CHECK(content_exists_anywhere(&acct, "obj-a", "bytes-Y", 7U) != 0);
	cl_write_clear(&w_x);
	cl_write_clear(&w_y);
	cl_copy_clear(&copy_x);
	cl_copy_clear(&copy_y);

	/* (b) modify called twice on copy and across became -> base stays unchanged. */
	memset(&as_y, 0, sizeof(as_y));
	CHECK(cl_store_create(acct.store, "new-b1", "root", "b1.txt", &fd_x, &w_x) == 0);
	(void)close(fd_x);
	as_y.file = w_x.file;
	as_y.object = "new-b1";
	as_y.base = "wrong-base";
	as_y.parent = "root";
	as_y.name = "b1.txt";
	as_y.modified = -1;
	CHECK(cl_store_modify(acct.store, &as_y, &w_y) == 0);
	CHECK(strcmp(w_y.base, "") == 0);
	cl_write_clear(&w_y);
	CHECK(cl_store_became(acct.store, "new-b1", "srv-b1", "v-srv") == 0);
	as_y.object = "srv-b1";
	as_y.base = "other-base";
	CHECK(cl_store_modify(acct.store, &as_y, &w_y) == 0);
	CHECK(strcmp(w_y.base, "v-srv") == 0);
	cl_write_clear(&w_y);
	cl_write_clear(&w_x);
	CHECK(cl_store_drop(acct.store, as_y.file, CL_WHY_DISCARDED) == 0);

	/* (c) drop(X), modify(Y) for same object, finish(X) -> ENOENT, Y intact. */
	CHECK(cl_store_create(acct.store, "obj-c", "root", "c.txt", &fd_x, &w_x) == 0);
	(void)close(fd_x);
	CHECK(cl_store_drop(acct.store, w_x.file, CL_WHY_REMOVED) == 0);
	CHECK(cl_store_create(acct.store, "obj-c", "root", "c.txt", &fd_y, &w_y) == 0);
	write_all_fd(fd_y, "Y-intact", 8U);
	(void)close(fd_y);
	CHECK(cl_store_finish(acct.store, w_x.file, 0, NULL, &res) == ENOENT);
	CHECK(cl_store_finish(acct.store, w_y.file, 0, NULL, &res) == 0);
	acct_run_sender(&acct);
	CHECK(content_exists_anywhere(&acct, "obj-c", "Y-intact", 8U) != 0);
	cl_write_clear(&w_x);
	cl_write_clear(&w_y);

	/* Truncate keeps k/c intact, and finish(unused=1) restores previous copy. */
	CHECK(cl_store_new_copy(acct.store, "obj-tr", "v1", 6U, &fd_x, &copy_x) == 0);
	write_all_fd(fd_x, "tr-old", 6U);
	(void)close(fd_x);
	memset(&as_x, 0, sizeof(as_x));
	as_x.object = "obj-tr";
	as_x.base = "v1";
	as_x.parent = "root";
	as_x.name = "tr.txt";
	as_x.modified = -1;
	CHECK(cl_store_truncate(acct.store, &as_x, &fd_y, &w_y) == 0);
	(void)close(fd_y);
	CHECK(cl_store_copy(acct.store, "obj-tr", &copy_y) == 0);
	CHECK(copy_y.file == copy_x.file);
	cl_copy_clear(&copy_y);
	CHECK(cl_store_finish(acct.store, w_y.file, 1, NULL, &res) == 0);
	CHECK(res.unchanged == 1 && res.made == 0);
	CHECK(cl_store_copy(acct.store, "obj-tr", &copy_y) == 0);
	CHECK(copy_y.file == copy_x.file);
	cl_copy_clear(&copy_x);
	cl_copy_clear(&copy_y);
	cl_write_clear(&w_y);

	/* (d) hold(X), modify(X) as new-x2, new_copy(obj-d), release hold, finish(X). */
	srv_put_item(&srv, acct.db, "obj-d", "root", "d.txt", "v1", "d-orig", 6U);
	CHECK(cl_store_new_copy(acct.store, "obj-d", "v1", 6U, &fd_x, &copy_x) == 0);
	write_all_fd(fd_x, "d-orig", 6U);
	(void)close(fd_x);
	cl_store_hold(acct.store, copy_x.file, 1);

	memset(&as_x, 0, sizeof(as_x));
	as_x.file = copy_x.file;
	as_x.object = "new-d-fork";
	as_x.base = "";
	as_x.parent = "root";
	as_x.name = "d (fork).txt";
	as_x.modified = -1;
	CHECK(cl_store_modify(acct.store, &as_x, &w_x) == 0);
	CHECK(cl_store_copy(acct.store, "obj-d", &copy_y) == ENOENT);

	CHECK(cl_store_new_copy(acct.store, "obj-d", "v2", 5U, &fd_y, &copy_y) == 0);
	write_all_fd(fd_y, "d-new", 5U);
	(void)close(fd_y);
	cl_store_hold(acct.store, copy_x.file, 0);

	(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, (unsigned long long)w_x.file);
	fd_x = open(p, O_RDWR | O_CLOEXEC);
	CHECK(fd_x >= 0);
	write_all_fd(fd_x, "X-preserved", 11U);
	(void)close(fd_x);
	CHECK(cl_store_finish(acct.store, w_x.file, 0, NULL, &res) == 0);
	acct_run_sender(&acct);
	CHECK(content_exists_anywhere(&acct, "new-d-fork", "X-preserved", 11U) != 0);
	cl_copy_clear(&copy_y);
	CHECK(cl_store_copy(acct.store, "obj-d", &copy_y) == 0);
	CHECK(copy_y.file != copy_x.file);
	cl_write_clear(&w_x);
	cl_copy_clear(&copy_x);
	cl_copy_clear(&copy_y);

	/* Reverse order in (d): new_copy first while held, then modify under new obj, release hold. */
	CHECK(cl_store_new_copy(acct.store, "obj-d2", "v1", 4U, &fd_x, &copy_x) == 0);
	write_all_fd(fd_x, "orig", 4U);
	(void)close(fd_x);
	cl_store_hold(acct.store, copy_x.file, 1);
	CHECK(cl_store_new_copy(acct.store, "obj-d2", "v2", 4U, &fd_y, &copy_y) == 0);
	write_all_fd(fd_y, "new2", 4U);
	(void)close(fd_y);
	as_x.file = copy_x.file;
	as_x.object = "new-d2-fork";
	g_hook_rename_fail = 1;
	g_hook_rename_errno = EIO;
	CHECK(cl_store_modify(acct.store, &as_x, &w_x) == EIO);
	cl_write_clear(&w_x);
	cl_store_hold(acct.store, copy_x.file, 0);
	CHECK(cl_store_modify(acct.store, &as_x, &w_x) == 0);
	(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, (unsigned long long)w_x.file);
	fd_x = open(p, O_RDWR | O_CLOEXEC);
	CHECK(fd_x >= 0);
	write_all_fd(fd_x, "X2-preserved", 12U);
	(void)close(fd_x);
	CHECK(cl_store_finish(acct.store, w_x.file, 0, NULL, &res) == 0);
	acct_run_sender(&acct);
	CHECK(content_exists_anywhere(&acct, "new-d2-fork", "X2-preserved", 12U) != 0);
	cl_write_clear(&w_x);
	cl_copy_clear(&copy_x);
	cl_copy_clear(&copy_y);

	acct_close(&acct);
	srv_free(&srv);
}

/* Test 5: power_lost_after_saved_by_rename. */
static void
test_power_lost_after_saved_by_rename(
	const char *base)
{
	int mode;

	/* mode 0: partial, 1: size 0, 2: file missing, 3: complete */
	for (mode = 0; mode < 4; mode++) {
		char dir[512];
		char sub[32];
		struct fake_service srv;
		struct test_acct acct;
		struct cl_write as, w;
		int fd;
		int rcnt;
		uint64_t uf;
		struct cl_store_result res;
		char p[PATH_MAX];

		(void)snprintf(sub, sizeof(sub), "pl_ren_%d", mode);
		make_fresh_dir(base, sub, dir, sizeof(dir));
		memset(&srv, 0, sizeof(srv));
		acct_open(&acct, dir, &srv, "boot1", 0U);
		srv_put_item(&srv, acct.db, "target-D", "root", "D.txt", "v-D", "safe-D-bytes", 12U);

		memset(&as, 0, sizeof(as));
		as.object = "new-temp-S";
		as.base = "";
		as.parent = "root";
		as.name = "D.txt";
		as.replaces = "target-D";
		as.replaces_version = "v-D";
		as.modified = -1;
		CHECK(cl_store_truncate(acct.store, &as, &fd, &w) == 0);
		if (mode == 0)
			write_all_fd(fd, "partial", 7U);
		else if (mode == 3)
			write_all_fd(fd, "complete-temp", 13U);
		(void)close(fd);
		if (mode == 2) {
			(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, (unsigned long long)w.file);
			CHECK(unlink(p) == 0);
		}
		cl_write_clear(&w);
		acct_close(&acct);

		/* Power loss (different boot) -> target-D must remain unchanged. */
		acct_open(&acct, dir, &srv, "boot2", 0U);
		rcnt = 0;
		CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
		if (mode == 1 || mode == 2) {
			CHECK(rcnt == 0);
			CHECK(cl_store_unfinished(acct.store, &uf) == ENOENT);
		} else {
			CHECK(rcnt == 1);
			CHECK(cl_store_unfinished(acct.store, &uf) == 0);
			CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == 0);
			CHECK(strcmp(res.object, "target-D") != 0);
			acct_run_sender(&acct);
		}
		CHECK(strcmp(srv_find(&srv, "target-D")->version, "v-D") == 0);
		CHECK(memcmp(srv_find(&srv, "target-D")->bytes, "safe-D-bytes", 12U) == 0);
		acct_close(&acct);
		srv_free(&srv);
	}
}

/* Test 6: removed_there_while_writing_here. */
static void
test_removed_there_while_writing_here(
	const char *base)
{
	char dir[512];
	struct fake_service srv;
	struct test_acct acct;
	int fd;
	struct cl_copy copy;
	struct cl_ranges rng;
	struct cl_write as, w;
	struct cl_store_result res;
	char ver[513], sha[65], p[PATH_MAX];
	struct ol_change ch;
	struct cl_edit ed;
	char *ptxt;
	size_t plen;

	make_fresh_dir(base, "rem_there", dir, sizeof(dir));
	memset(&srv, 0, sizeof(srv));
	acct_open(&acct, dir, &srv, "boot1", 0U);
	compute_hashes_buf("orig", 4U, ver, sha);
	srv_put_item(&srv, acct.db, "obj-rt", "folder-A", "note.txt", ver, "orig", 4U);
	CHECK(cl_store_new_copy(acct.store, "obj-rt", ver, 4U, &fd, &copy) == 0);
	write_all_fd(fd, "orig", 4U);
	(void)close(fd);
	rng.count = 0U;
	rng.list = NULL;
	rng.whole = 1U;
	CHECK(cl_store_filled(acct.store, "obj-rt", copy.file, &rng, sha) == 0);

	memset(&as, 0, sizeof(as));
	as.file = copy.file;
	as.object = "obj-rt";
	as.base = ver;
	memcpy(as.base_sha256, sha, 65U);
	as.parent = "folder-A";
	as.name = "note.txt";
	as.modified = -1;
	CHECK(cl_store_modify(acct.store, &as, &w) == 0);
	(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, (unsigned long long)w.file);
	fd = open(p, O_RDWR | O_CLOEXEC);
	CHECK(fd >= 0);
	write_all_fd(fd, "edited-offline", 14U);
	(void)close(fd);

	/* Remote item disappears before reopen and finish. */
	srv_remove_item_db(&srv, acct.db, "obj-rt", 0);
	acct_close(&acct);

	acct_open(&acct, dir, &srv, "boot1", 0U);
	CHECK(cl_store_recover(acct.store, restored_cb, &fd) == 0);
	CHECK(cl_store_unfinished(acct.store, &copy.file) == 0);
	CHECK(cl_store_finish(acct.store, copy.file, 0, NULL, &res) == 0);
	CHECK(res.made == CL_CONTENT);

	memset(&ch, 0, sizeof(ch));
	CHECK(ol_queue_next(acct.queue, "obj-rt", 0U, &ch) == 0);
	CHECK(ch.op == CL_CONTENT);
	ptxt = NULL;
	plen = 0U;
	CHECK(ol_json_write(ch.patch, &ptxt, &plen) == 0);
	memset(&ed, 0, sizeof(ed));
	CHECK(cl_edit_read(ptxt, plen, &ed) == 0);
	free(ptxt);
	CHECK(ed.parent != NULL && strcmp(ed.parent, "folder-A") == 0);
	CHECK(ed.name != NULL && strcmp(ed.name, "note.txt") == 0);
	cl_edit_clear(&ed);
	ol_change_clear(&ch);
	cl_write_clear(&w);
	cl_copy_clear(&copy);
	acct_close(&acct);
	srv_free(&srv);
}

static void
child_open_damaged_fn(
	void *arg)
{
	struct crash_step_ctx *c;
	struct test_acct acct;

	c = arg;
	acct_open(&acct, c->dir, &c->srv, c->boot, 1U);
	acct_close(&acct);
}

/* Leaves a file without a record in the edit/ of an account not opened yet. */
static void
leave_stray(
	const char *dir,
	uint64_t file,
	const void *bytes,
	size_t len)
{
	char path[PATH_MAX];
	int fd;

	(void)snprintf(path, sizeof(path), "%s/edit", dir);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/edit/%016llx", dir, (unsigned long long)file);
	fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	CHECK(fd >= 0);
	write_all_fd(fd, bytes, len);
	(void)close(fd);
}

/* Counts the files of a folder, or those that hold just these bytes. */
static int
count_files(
	const char *dir,
	const void *bytes,
	size_t len)
{
	struct dirent *entry;
	DIR *directory;
	char path[PATH_MAX];
	int count;

	count = 0;
	directory = opendir(dir);
	if (directory == NULL)
		return 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		(void)snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
		if (bytes == NULL || file_matches_bytes(path, bytes, len) != 0)
			count++;
	}
	(void)closedir(directory);
	return count;
}

/* Rescues every stray of one account, beside another thread that does the same. */
static void *
rescue_worker_fn(
	void *argument)
{
	struct test_acct *acct;
	unsigned moved;
	int error;

	acct = argument;
	moved = 0U;
	error = cl_store_rescue(acct->store, NULL, &moved);
	if (error != 0 || moved != RESCUE_FILES)
		printf("rescued %u of %u files, error %d\n", moved, RESCUE_FILES, error);
	return NULL;
}

/* Opens two accounts, each with its files left without a record, that share the rescue folder. */
static void
open_rescue_pair(
	const char *dir_a,
	const char *dir_b,
	struct fake_service *srv,
	struct test_acct *a,
	struct test_acct *b)
{
	int restored;

	restored = 0;
	acct_open(a, dir_a, srv, "boot1", 0U);
	acct_open(b, dir_b, srv, "boot1", 0U);
	CHECK(cl_store_recover(a->store, restored_cb, &restored) == 0);
	CHECK(cl_store_recover(b->store, restored_cb, &restored) == 0);
}

/*
 * Two accounts of one service rescue files of the same number into the one
 * folder, where the user has things of that name too: every one is there after.
 */
static void
test_rescue_names(
	const char *base)
{
	char dir_a[512], dir_b[512], path[PATH_MAX];
	struct fake_service srv;
	struct test_acct a, b;
	struct stat st;
	unsigned moved;
	int fd;

	memset(&srv, 0, sizeof(srv));
	make_fresh_dir(base, "resc_a", dir_a, sizeof(dir_a));
	make_fresh_dir(base, "resc_b", dir_b, sizeof(dir_b));
	(void)snprintf(g_shared_rescue, sizeof(g_shared_rescue), "%s/resc_out", base);
	CHECK(mkdir(g_shared_rescue, 0700) == 0);

	/* The user's own: a file at the name, and a link that leads nowhere at the next one. */
	(void)snprintf(path, sizeof(path), "%s/%016llx", g_shared_rescue, RESCUE_FILE);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	CHECK(write(fd, "of the user", 11U) == 11);
	(void)close(fd);
	(void)snprintf(path, sizeof(path), "%s/%016llx (2)", g_shared_rescue, RESCUE_FILE);
	CHECK(symlink("nowhere", path) == 0);

	leave_stray(dir_a, RESCUE_FILE, "account a", 9U);
	leave_stray(dir_b, RESCUE_FILE, "account b", 9U);
	open_rescue_pair(dir_a, dir_b, &srv, &a, &b);
	CHECK(cl_store_rescue(a.store, NULL, &moved) == 0);
	CHECK(moved == 1U);
	CHECK(cl_store_rescue(b.store, NULL, &moved) == 0);
	CHECK(moved == 1U);
	printf("rescued beside the user's: %d files, user's %d, a's %d, b's %d\n",
	       count_files(g_shared_rescue, NULL, 0U),
	       count_files(g_shared_rescue, "of the user", 11U),
	       count_files(g_shared_rescue, "account a", 9U),
	       count_files(g_shared_rescue, "account b", 9U));
	CHECK(count_files(g_shared_rescue, NULL, 0U) == 4);
	CHECK(count_files(g_shared_rescue, "of the user", 11U) == 1);
	CHECK(lstat(path, &st) == 0 && S_ISLNK(st.st_mode));
	(void)snprintf(path, sizeof(path), "%s/%016llx (3)", g_shared_rescue, RESCUE_FILE);
	CHECK(file_matches_bytes(path, "account a", 9U) != 0);
	(void)snprintf(path, sizeof(path), "%s/%016llx (4)", g_shared_rescue, RESCUE_FILE);
	CHECK(file_matches_bytes(path, "account b", 9U) != 0);
	(void)snprintf(path, sizeof(path), "%s/edit/%016llx", dir_a, RESCUE_FILE);
	CHECK(lstat(path, &st) != 0);
	acct_close(&a);
	acct_close(&b);
	g_shared_rescue[0] = '\0';
	srv_free(&srv);
}

/* A file that cannot get its name stays where it was, and nothing half made is left. */
static void
test_rescue_refused(
	const char *base)
{
	char dir_a[512], dir_b[512], path[PATH_MAX];
	struct fake_service srv;
	struct test_acct a, b;
	unsigned moved;

	memset(&srv, 0, sizeof(srv));
	make_fresh_dir(base, "resc_e", dir_a, sizeof(dir_a));
	make_fresh_dir(base, "resc_f", dir_b, sizeof(dir_b));
	(void)snprintf(g_shared_rescue, sizeof(g_shared_rescue), "%s/resc_refused", base);
	leave_stray(dir_a, RESCUE_FILE, "account a", 9U);
	open_rescue_pair(dir_a, dir_b, &srv, &a, &b);
	(void)snprintf(path, sizeof(path), "%s/edit/%016llx", dir_a, RESCUE_FILE);

	/* The name is refused for another reason than being taken. */
	g_hook_link_fail = 1;
	g_hook_link_errno = EIO;
	CHECK(cl_store_rescue(a.store, NULL, &moved) == EIO);
	CHECK(moved == 0U);
	CHECK(count_files(g_shared_rescue, NULL, 0U) == 0);
	CHECK(file_matches_bytes(path, "account a", 9U) != 0);

	/* The folder cannot be flushed: the file's flush is let through, the folder's is not. */
	g_hook_fsync_fail = 1;
	g_hook_fsync_skip = 1;
	g_hook_fsync_errno = EIO;
	CHECK(cl_store_rescue(a.store, NULL, &moved) == EIO);
	CHECK(moved == 0U);
	CHECK(count_files(g_shared_rescue, NULL, 0U) == 0);
	CHECK(file_matches_bytes(path, "account a", 9U) != 0);

	/* Nothing in the way: the plain name. */
	CHECK(cl_store_rescue(a.store, NULL, &moved) == 0);
	CHECK(moved == 1U);
	(void)snprintf(path, sizeof(path), "%s/%016llx", g_shared_rescue, RESCUE_FILE);
	CHECK(file_matches_bytes(path, "account a", 9U) != 0);
	CHECK(count_files(g_shared_rescue, NULL, 0U) == 1);
	acct_close(&a);
	acct_close(&b);
	g_shared_rescue[0] = '\0';
	srv_free(&srv);
}

/* Two accounts rescue files of the same numbers at the same time, as the daemon's threads do. */
static void
test_rescue_together(
	const char *base)
{
	static char bytes[RESCUE_BYTES];
	char dir_a[512], dir_b[512];
	struct fake_service srv;
	struct test_acct a, b;
	pthread_t th_a, th_b;
	unsigned i;
	int whole;

	memset(&srv, 0, sizeof(srv));
	make_fresh_dir(base, "resc_c", dir_a, sizeof(dir_a));
	make_fresh_dir(base, "resc_d", dir_b, sizeof(dir_b));
	(void)snprintf(g_shared_rescue, sizeof(g_shared_rescue), "%s/resc_both", base);
	for (i = 0U; i < RESCUE_FILES; i++) {
		memset(bytes, (int)(1U + i), sizeof(bytes));
		leave_stray(dir_a, RESCUE_FILE + i, bytes, sizeof(bytes));
		memset(bytes, (int)(101U + i), sizeof(bytes));
		leave_stray(dir_b, RESCUE_FILE + i, bytes, sizeof(bytes));
	}
	open_rescue_pair(dir_a, dir_b, &srv, &a, &b);
	CHECK(pthread_create(&th_a, NULL, rescue_worker_fn, &a) == 0);
	CHECK(pthread_create(&th_b, NULL, rescue_worker_fn, &b) == 0);
	CHECK(pthread_join(th_a, NULL) == 0);
	CHECK(pthread_join(th_b, NULL) == 0);
	whole = 0;
	for (i = 0U; i < RESCUE_FILES; i++) {
		memset(bytes, (int)(1U + i), sizeof(bytes));
		whole += count_files(g_shared_rescue, bytes, sizeof(bytes));
		memset(bytes, (int)(101U + i), sizeof(bytes));
		whole += count_files(g_shared_rescue, bytes, sizeof(bytes));
	}
	printf("rescued together: %d of %u files whole\n", whole, 2U * RESCUE_FILES);
	CHECK(whole == 2 * (int)RESCUE_FILES);
	CHECK(count_files(g_shared_rescue, NULL, 0U) == whole);
	acct_close(&a);
	acct_close(&b);
	g_shared_rescue[0] = '\0';
	srv_free(&srv);
}

/* Test 7: store_lost (damaged=1, truncated frames, kill mid-open), stray_stays, given_up. */
static void
test_store_lost_stray_given_up(
	const char *base)
{
	char dir[512];
	struct fake_service srv;
	struct test_acct acct;
	int fd;
	struct cl_copy copy;
	struct cl_ranges rng;
	struct cl_write as, w;
	char ver[513], sha[65], p[PATH_MAX];
	struct stat st;
	uint64_t fnum;
	size_t at;
	uint64_t stray_f, stray_sz;
	unsigned moved;
	int rcnt;

	/* 7a: truncate DB back before modify commit -> old k/c revives unless damaged=1 clears k/c. */
	make_fresh_dir(base, "store_lost_mod", dir, sizeof(dir));
	memset(&srv, 0, sizeof(srv));
	acct_open(&acct, dir, &srv, "boot1", 0U);
	compute_hashes_buf("srv-v1", 6U, ver, sha);
	srv_put_item(&srv, acct.db, "obj-sl", "root", "sl.txt", ver, "srv-v1", 6U);
	CHECK(cl_store_new_copy(acct.store, "obj-sl", ver, 6U, &fd, &copy) == 0);
	write_all_fd(fd, "srv-v1", 6U);
	(void)close(fd);
	rng.count = 0U;
	rng.list = NULL;
	rng.whole = 1U;
	CHECK(cl_store_filled(acct.store, "obj-sl", copy.file, &rng, sha) == 0);
	acct_close(&acct);

	/* Records DB size before modify commit, then corrupts only the modify frame. */
	acct_open(&acct, dir, &srv, "boot1", 0U);
	CHECK(stat(acct.db_path, &st) == 0);
	{
		off_t mod_off;
		off_t mod_end;
		struct ol_batch *b;
		int dfd;
		unsigned char byte;

		mod_off = st.st_size;
		memset(&as, 0, sizeof(as));
		as.file = copy.file;
		as.object = "obj-sl";
		as.base = ver;
		memcpy(as.base_sha256, sha, 65U);
		as.parent = "root";
		as.name = "sl.txt";
		as.modified = -1;
		CHECK(cl_store_modify(acct.store, &as, &w) == 0);
		(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, (unsigned long long)w.file);
		fd = open(p, O_RDWR | O_CLOEXEC);
		CHECK(fd >= 0);
		write_all_fd(fd, "USER-EDITED-DATA", 16U);
		(void)close(fd);
		fnum = w.file;
		cl_write_clear(&w);
		cl_copy_clear(&copy);

		CHECK(stat(acct.db_path, &st) == 0);
		mod_end = st.st_size;
		CHECK(mod_end > mod_off + 12);

		/* Appends one valid frame after modify so ol_db_open repairs mid-file damage. */
		CHECK(ol_batch_new(&b) == 0);
		CHECK(ol_batch_put(b, "k/marker", "1", 1U) == 0);
		CHECK(ol_db_commit(acct.db, b) == 0);
		ol_batch_free(b);
		acct_close(&acct);

		dfd = open(acct.db_path, O_RDWR | O_CLOEXEC);
		CHECK(dfd >= 0);
		CHECK(pread(dfd, &byte, 1U, mod_off + 8) == 1);
		byte ^= 0xffU;
		CHECK(pwrite(dfd, &byte, 1U, mod_off + 8) == 1);
		(void)close(dfd);
	}
	acct_open(&acct, dir, &srv, "boot1", 0U);
	CHECK(acct.damaged != 0U);
	/* Edited file must NOT be handed out as a cached copy! */
	CHECK(cl_store_copy(acct.store, "obj-sl", &copy) == ENOENT);
	/* Before recover, strays sees it. */
	at = 0U;
	CHECK(cl_store_strays(acct.store, &at, &stray_f, &stray_sz) == 0);
	CHECK(stray_f == fnum && stray_sz == 16U);
	rcnt = 0;
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
	/* After recover, stray_stays with ENOSPC/EIO in rescue. */
	g_hook_write_fail = 1;
	g_hook_write_errno = ENOSPC;
	moved = 0U;
	CHECK(cl_store_rescue(acct.store, NULL, &moved) == ENOSPC);
	CHECK(moved == 0U);
	at = 0U;
	CHECK(cl_store_strays(acct.store, &at, &stray_f, &stray_sz) == 0);
	CHECK(stray_f == fnum);
	/* Retries rescue after space clears -> succeeds and moves to rescue/. */
	CHECK(cl_store_rescue(acct.store, NULL, &moved) == 0);
	CHECK(moved == 1U);
	(void)snprintf(p, sizeof(p), "%s/rescue/%016llx", dir, (unsigned long long)fnum);
	CHECK(file_matches_bytes(p, "USER-EDITED-DATA", 16U) != 0);
	at = 0U;
	CHECK(cl_store_strays(acct.store, &at, &stray_f, &stray_sz) == ENOENT);
	acct_close(&acct);
	srv_free(&srv);

	/* 7b: kill mid-open(damaged=1) during 1000-batch k/c deletion, reopen damaged=1 again. */
	{
		struct crash_step_ctx ctx;
		int i;

		memset(&ctx, 0, sizeof(ctx));
		make_fresh_dir(base, "dmg_kill", ctx.dir, sizeof(ctx.dir));
		ctx.boot = "boot1";
		acct_open(&acct, ctx.dir, &ctx.srv, "boot1", 0U);
		g_hook_fsync_noop = 1;
		for (i = 0; i < 1200; i++) {
			char oname[32];

			(void)snprintf(oname, sizeof(oname), "o-%d", i);
			CHECK(cl_store_new_copy(acct.store, oname, "v1", 0U, NULL, NULL) == 0);
		}
		g_hook_fsync_noop = 0;
		acct_close(&acct);

		run_forked_kill("open_damaged_batch", 0, child_open_damaged_fn, &ctx);

		acct_open(&acct, ctx.dir, &ctx.srv, "boot1", 1U);
		for (i = 0; i < 1200; i++) {
			char oname[32];

			(void)snprintf(oname, sizeof(oname), "o-%d", i);
			CHECK(cl_store_copy(acct.store, oname, &copy) == ENOENT);
		}
		acct_close(&acct);
	}

	/* 7c: given_up (let_go -> write -> kill -> k/c gone). */
	make_fresh_dir(base, "given_up", dir, sizeof(dir));
	memset(&srv, 0, sizeof(srv));
	acct_open(&acct, dir, &srv, "boot1", 0U);
	CHECK(cl_store_new_copy(acct.store, "obj-gu", "v1", 5U, &fd, &copy) == 0);
	write_all_fd(fd, "hello", 5U);
	CHECK(cl_store_let_go(acct.store, copy.file) == 0);
	write_all_fd(fd, "unlinked-tmp", 12U);
	(void)close(fd);
	cl_copy_clear(&copy);
	acct_close(&acct);

	acct_open(&acct, dir, &srv, "boot2", 0U);
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
	CHECK(cl_store_copy(acct.store, "obj-gu", &copy) == ENOENT);
	acct_close(&acct);
	srv_free(&srv);
}

/* Test 8: 300 seeds x 1,000 steps randomized model + eviction_keeps_edits. */
static void
test_random_and_eviction(
	const char *base)
{
	uint64_t seed;
	unsigned s;
	char dir[512];
	struct fake_service srv;
	struct test_acct acct;
	struct model_entry mods[32];
	uint64_t seen_nums[4096];
	size_t seen_count;
	int step;
	int rcnt;

	/* 8a: 300 seeds x 1,000 steps verifying zero data loss and unique file numbers. */
	for (s = 0U; s < 300U; s++) {
		uint64_t rng;
		char sub[32];
		int boot_no;

		g_hook_fsync_noop = (s >= 5U) ? 1 : 0;

		rng = 0x12345678ULL + (uint64_t)s * 9973ULL;
		seed = rng;
		(void)snprintf(sub, sizeof(sub), "rand_%u", s);
		make_fresh_dir(base, sub, dir, sizeof(dir));
		memset(&srv, 0, sizeof(srv));
		memset(mods, 0, sizeof(mods));
		seen_count = 0U;
		boot_no = 1;
		acct_open(&acct, dir, &srv, "b1", 0U);
		rcnt = 0;
		CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);

		for (step = 0; step < 1000; step++) {
			unsigned op;
			unsigned slot;
			struct model_entry *m;

			op = (unsigned)(rng_next(&rng) % 10U);
			slot = (unsigned)(rng_next(&rng) % 8U);
			m = &mods[slot];

			if (op == 0U && m->active == 0) {
				int fd;
				struct cl_write w;
				unsigned char buf[64];
				size_t blen;
				size_t k;

				(void)snprintf(m->object, sizeof(m->object), "new-r-%u-%d", slot, step);
				blen = (size_t)(rng_next(&rng) % 48U) + 1U;
				for (k = 0U; k < blen; k++)
					buf[k] = (unsigned char)(rng_next(&rng) & 0xffU);
				fd = -1;
				memset(&w, 0, sizeof(w));
				if (cl_store_create(acct.store, m->object, "root", "f.bin", &fd, &w) == 0) {
					for (k = 0U; k < seen_count; k++)
						CHECK(seen_nums[k] != w.file);
					if (seen_count < 4096U)
						seen_nums[seen_count++] = w.file;
					write_all_fd(fd, buf, blen);
					(void)close(fd);
					m->active = 1;
					m->in_kw = 1;
					m->delivered = 0;
					m->file = w.file;
					m->len = blen;
					m->bytes = malloc(blen);
					memcpy(m->bytes, buf, blen);
					sha256_bytes_hex(buf, blen, m->sha256);
					cl_write_clear(&w);
				}
			} else if (op == 1U && m->active != 0 && m->in_kw != 0) {
				int fd;
				int shared;
				unsigned char buf[64];
				size_t blen;
				size_t k;

				fd = -1;
				shared = 0;
				if (cl_store_open_write(acct.store, m->file, &fd, &shared) == 0 && shared == 0) {
					blen = (size_t)(rng_next(&rng) % 48U) + 1U;
					for (k = 0U; k < blen; k++)
						buf[k] = (unsigned char)(rng_next(&rng) & 0xffU);
					write_all_fd(fd, buf, blen);
					free(m->bytes);
					m->len = blen;
					m->bytes = malloc(blen);
					memcpy(m->bytes, buf, blen);
					sha256_bytes_hex(buf, blen, m->sha256);
				}
				if (fd >= 0)
					(void)close(fd);
			} else if (op == 2U && m->active != 0 && m->in_kw != 0) {
				struct cl_store_result res;

				memset(&res, 0, sizeof(res));
				if (cl_store_finish(acct.store, m->file, 0, NULL, &res) == 0) {
					m->in_kw = 0;
					m->delivered = 1;
				}
			} else if (op == 3U && m->active != 0 && m->in_kw == 0) {
				struct cl_copy copy;

				if (cl_store_copy(acct.store, m->object, &copy) == 0) {
					struct cl_write as, w;

					memset(&as, 0, sizeof(as));
					as.file = copy.file;
					as.object = m->object;
					as.base = copy.version;
					memcpy(as.base_sha256, copy.sha256, 65U);
					as.parent = "root";
					as.name = "f.bin";
					as.modified = -1;
					memset(&w, 0, sizeof(w));
					if (cl_store_modify(acct.store, &as, &w) == 0) {
						m->in_kw = 1;
						m->file = w.file;
						cl_write_clear(&w);
					}
					cl_copy_clear(&copy);
				}
			} else if (op == 4U && m->active != 0 && m->in_kw != 0) {
				if (cl_store_drop(acct.store, m->file, CL_WHY_DISCARDED) == 0) {
					free(m->bytes);
					memset(m, 0, sizeof(*m));
				}
			} else if (op == 5U) {
				acct_run_sender(&acct);
			} else if (op == 6U && m->active != 0) {
				struct ol_change qch;

				memset(&qch, 0, sizeof(qch));
				if (ol_queue_next(acct.queue, m->object, 0ULL, &qch) == ENOENT) {
					char new_id[128];
					struct fake_remote_item *rit;

					(void)snprintf(new_id, sizeof(new_id), "srv-%u-%d", slot, step);
					rit = srv_find(&srv, m->object);
					if (rit != NULL) {
						srv_put_item(&srv, acct.db, new_id, rit->parent, rit->name, "v-bec", rit->bytes, rit->len);
						srv_remove_item_db(&srv, acct.db, m->object, 0);
					}
					if (cl_store_became(acct.store, m->object, new_id, "v-bec") == 0)
						(void)snprintf(m->object, sizeof(m->object), "%s", new_id);
				} else {
					ol_change_clear(&qch);
				}
			} else if (op == 7U) {
				uint64_t freed;

				(void)cl_store_make_room(acct.store, 0ULL, &freed);
			} else if (op == 8U) {
				char bbuf[32];
				uint64_t uf;

				acct_close(&acct);
				boot_no++;
				(void)snprintf(bbuf, sizeof(bbuf), "b%d", boot_no);
				acct_open(&acct, dir, &srv, bbuf, 0U);
				CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
				while (cl_store_unfinished(acct.store, &uf) == 0) {
					struct cl_store_result res;
					struct cl_write kw;
					int have_kw;
					size_t idx;

					memset(&kw, 0, sizeof(kw));
					have_kw = (cl_store_write(acct.store, uf, &kw) == 0) ? 1 : 0;
					memset(&res, 0, sizeof(res));
					if (cl_store_finish(acct.store, uf, 0, NULL, &res) == 0) {
						for (idx = 0U; idx < 8U; idx++) {
							if (mods[idx].active != 0 && mods[idx].file == uf) {
								mods[idx].in_kw = 0;
								if (have_kw != 0 &&
								    (res.unchanged == 0 ||
								     strncmp(kw.object, "new-restored-", 13U) != 0))
									(void)snprintf(mods[idx].object, sizeof(mods[idx].object), "%s", kw.object);
							}
						}
					}
					if (have_kw != 0)
						cl_write_clear(&kw);
				}
			}
		}

		/* Final check: every model-succeeded content must exist somewhere intact! */
		{
			size_t idx;

			for (idx = 0U; idx < 8U; idx++) {
				if (mods[idx].active != 0) {
					CHECK(content_exists_anywhere(&acct, mods[idx].object, mods[idx].bytes, mods[idx].len) != 0);
					free(mods[idx].bytes);
				}
			}
		}
		acct_close(&acct);
		srv_free(&srv);
	}
	g_hook_fsync_noop = 0;
	printf("cloud-store: random 300 seeds x 1000 steps PASS (last_seed=0x%llx)\n", (unsigned long long)seed);

	/* 8b: eviction_keeps_edits (respects hold, st_nlink>1, edit/, payload/, and mtime order). */
	make_fresh_dir(base, "eviction", dir, sizeof(dir));
	memset(&srv, 0, sizeof(srv));
	acct_open(&acct, dir, &srv, "boot1", 0U);
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);

	{
		struct cl_copy c1, c2, c_held, c_linked;
		int fd;
		struct cl_write w;
		char p[PATH_MAX], payp[PATH_MAX];
		uint64_t freed;
		char edit_dir[PATH_MAX], pay_dir[PATH_MAX];

		g_test_clock = 1000;
		CHECK(cl_store_new_copy(acct.store, "ev-1", "v1", 4096U, &fd, &c1) == 0);
		write_all_fd(fd, "aaaa", 4U);
		(void)close(fd);
		CHECK(cl_store_open_copy(acct.store, "ev-1", &c1, &fd, &rcnt) == 0);
		(void)close(fd);

		g_test_clock = 2000;
		CHECK(cl_store_new_copy(acct.store, "ev-2", "v1", 4096U, &fd, &c2) == 0);
		write_all_fd(fd, "bbbb", 4U);
		(void)close(fd);
		CHECK(cl_store_open_copy(acct.store, "ev-2", &c2, &fd, &rcnt) == 0);
		(void)close(fd);

		g_test_clock = 500;
		CHECK(cl_store_new_copy(acct.store, "ev-held", "v1", 4096U, &fd, &c_held) == 0);
		write_all_fd(fd, "cccc", 4U);
		(void)close(fd);
		CHECK(cl_store_open_copy(acct.store, "ev-held", &c_held, &fd, &rcnt) == 0);
		(void)close(fd);
		cl_store_hold(acct.store, c_held.file, 1);

		g_test_clock = 100;
		CHECK(cl_store_new_copy(acct.store, "ev-link", "v1", 4096U, &fd, &c_linked) == 0);
		write_all_fd(fd, "dddd", 4U);
		(void)close(fd);
		CHECK(cl_store_open_copy(acct.store, "ev-link", &c_linked, &fd, &rcnt) == 0);
		(void)close(fd);
		(void)snprintf(p, sizeof(p), "%s/cache/%016llx", dir, (unsigned long long)c_linked.file);
		(void)snprintf(payp, sizeof(payp), "%s/payload/00000000-0000-4000-8000-000000000099", dir);
		CHECK(link(p, payp) == 0);

		/* Also creates an active edit/ file. */
		CHECK(cl_store_create(acct.store, "ev-edit", "root", "e.txt", &fd, &w) == 0);
		write_all_fd(fd, "edit-keep", 9U);
		(void)close(fd);

		/* Forces 3 bytes eviction on a simulated 10 GiB fs (4 bytes each for ev-1, ev-2). */
		g_hook_statvfs_active = 1;
		g_hook_statvfs_total = 10ULL * 1024ULL * 1024ULL * 1024ULL;
		g_hook_statvfs_avail = 2ULL * 1024ULL * 1024ULL * 1024ULL;
		freed = 0ULL;
		(void)cl_store_make_room(acct.store, 3ULL, &freed);
		g_hook_statvfs_active = 0;

		/* Oldest unheld unlinked (ev-1, t=1000) evicted; ev-2 stays; held/linked/edit/payload stay! */
		cl_copy_clear(&c1);
		cl_copy_clear(&c2);
		cl_copy_clear(&c_held);
		cl_copy_clear(&c_linked);
		CHECK(cl_store_copy(acct.store, "ev-1", &c1) == ENOENT);
		CHECK(cl_store_copy(acct.store, "ev-2", &c2) == 0);
		CHECK(cl_store_copy(acct.store, "ev-held", &c_held) == 0);
		CHECK(cl_store_copy(acct.store, "ev-link", &c_linked) == 0);
		(void)snprintf(edit_dir, sizeof(edit_dir), "%s/edit", dir);
		(void)snprintf(pay_dir, sizeof(pay_dir), "%s/payload", dir);
		CHECK(count_dir_files(edit_dir) == 1U);
		CHECK(count_dir_files(pay_dir) == 1U);

		cl_store_hold(acct.store, c_held.file, 0);
		cl_copy_clear(&c1);
		cl_copy_clear(&c2);
		cl_copy_clear(&c_held);
		cl_copy_clear(&c_linked);
		cl_write_clear(&w);
	}
	acct_close(&acct);
	srv_free(&srv);
}

/*
 * cl_store_room: the free space plus every copy that may go (none held, being
 * written or shared with a payload), less the reserve; 0 when that is short.
 * The reserve of a 10 GiB file system is 2 GiB (a tenth is less).
 */
static void
test_room_value(
	const char *base)
{
	struct fake_service srv;
	struct test_acct acct;
	struct cl_copy c_a, c_b, c_held, c_linked, c_sparse;
	struct cl_write w;
	char dir[512];
	char cache[PATH_MAX], payload[PATH_MAX];
	unsigned char bytes[8192];
	uint64_t room;
	int rcnt;
	int fd;

	printf("== test_room_value\n");
	make_fresh_dir(base, "room_value", dir, sizeof(dir));
	memset(&srv, 0, sizeof(srv));
	acct_open(&acct, dir, &srv, "boot1", 0U);
	memset(bytes, 'r', sizeof(bytes));
	g_hook_statvfs_total = 10ULL * 1024ULL * 1024ULL * 1024ULL;

	CHECK(cl_store_new_copy(acct.store, "r-a", "v1", 4096U, &fd, &c_a) == 0);
	write_all_fd(fd, bytes, 4096U);
	(void)close(fd);
	CHECK(cl_store_new_copy(acct.store, "r-b", "v1", 8192U, &fd, &c_b) == 0);
	write_all_fd(fd, bytes, 8192U);
	(void)close(fd);
	CHECK(cl_store_new_copy(acct.store, "r-held", "v1", 4096U, &fd, &c_held) == 0);
	write_all_fd(fd, bytes, 4096U);
	(void)close(fd);
	cl_store_hold(acct.store, c_held.file, 1);
	CHECK(cl_store_new_copy(acct.store, "r-link", "v1", 4096U, &fd, &c_linked) == 0);
	write_all_fd(fd, bytes, 4096U);
	(void)close(fd);
	(void)snprintf(cache, sizeof(cache), "%s/cache/%016llx", dir, (unsigned long long)c_linked.file);
	(void)snprintf(payload, sizeof(payload), "%s/payload/00000000-0000-4000-8000-000000000098", dir);
	CHECK(link(cache, payload) == 0);
	/* A copy with no byte written takes no blocks. */
	CHECK(cl_store_new_copy(acct.store, "r-sparse", "v1", 1048576U, &fd, &c_sparse) == 0);
	(void)close(fd);
	CHECK(cl_store_create(acct.store, "r-edit", "root", "e.txt", &fd, &w) == 0);
	write_all_fd(fd, bytes, 4096U);
	(void)close(fd);

	/* Before the recovery no copy may go. */
	g_hook_statvfs_active = 1;
	g_hook_statvfs_avail = 3ULL * 1024ULL * 1024ULL * 1024ULL;
	room = 0ULL;
	CHECK(cl_store_room(acct.store, &room) == 0);
	CHECK(room == 1024ULL * 1024ULL * 1024ULL);
	g_hook_statvfs_active = 0;
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);

	/* The copies that may go are a (4096) and b (8192). */
	g_hook_statvfs_active = 1;
	CHECK(cl_store_room(acct.store, &room) == 0);
	CHECK(room == 1024ULL * 1024ULL * 1024ULL + 12288ULL);

	/* The held one counts once it is let go. */
	cl_store_hold(acct.store, c_held.file, 0);
	CHECK(cl_store_room(acct.store, &room) == 0);
	CHECK(room == 1024ULL * 1024ULL * 1024ULL + 16384ULL);

	/* Short of the reserve by more than the copies: none. */
	g_hook_statvfs_avail = 2ULL * 1024ULL * 1024ULL * 1024ULL - 1048576ULL;
	CHECK(cl_store_room(acct.store, &room) == 0);
	CHECK(room == 0ULL);
	g_hook_statvfs_active = 0;

	cl_copy_clear(&c_a);
	cl_copy_clear(&c_b);
	cl_copy_clear(&c_held);
	cl_copy_clear(&c_linked);
	cl_copy_clear(&c_sparse);
	cl_write_clear(&w);
	acct_close(&acct);
	srv_free(&srv);
}

/* Of 1000 copies, the ones opened longest ago go first, and the older number of two alike. */
static void
test_room_order(
	const char *base)
{
	struct fake_service srv;
	struct test_acct acct;
	struct cl_copy copy;
	char dir[512];
	char object[32];
	unsigned char bytes[4096];
	int64_t opened[1000];
	uint64_t freed;
	unsigned i, j, before, wrong;
	int rcnt;
	int fd;
	int error;

	printf("== test_room_order\n");
	make_fresh_dir(base, "room_order", dir, sizeof(dir));
	memset(&srv, 0, sizeof(srv));
	acct_open(&acct, dir, &srv, "boot1", 0U);
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
	memset(bytes, 'o', sizeof(bytes));
	g_hook_fsync_noop = 1;
	for (i = 0U; i < 1000U; i++) {
		opened[i] = 1000 + (int64_t)((i * 7919U) % 250U);
		g_test_clock = opened[i];
		(void)snprintf(object, sizeof(object), "o-%04u", i);
		CHECK(cl_store_new_copy(acct.store, object, "v1", sizeof(bytes), &fd, &copy) == 0);
		write_all_fd(fd, bytes, sizeof(bytes));
		(void)close(fd);
		CHECK(cl_store_open_copy(acct.store, object, &copy, &fd, &rcnt) == 0);
		(void)close(fd);
		cl_copy_clear(&copy);
	}

	/* The free space stays at the reserve, so that exactly 500 copies of 4096 bytes go. */
	g_hook_statvfs_active = 1;
	g_hook_statvfs_total = 10ULL * 1024ULL * 1024ULL * 1024ULL;
	g_hook_statvfs_avail = 2ULL * 1024ULL * 1024ULL * 1024ULL;
	freed = 0ULL;
	CHECK(cl_store_make_room(acct.store, 500ULL * 4096ULL, &freed) == 0);
	g_hook_statvfs_active = 0;
	g_hook_fsync_noop = 0;
	CHECK(freed == 500ULL * 4096ULL);
	wrong = 0U;
	for (i = 0U; i < 1000U; i++) {
		before = 0U;
		for (j = 0U; j < 1000U; j++) {
			if (opened[j] < opened[i] || (opened[j] == opened[i] && j < i))
				before++;
		}
		(void)snprintf(object, sizeof(object), "o-%04u", i);
		error = cl_store_copy(acct.store, object, &copy);
		if (error == 0)
			cl_copy_clear(&copy);
		if (before < 500U && error != ENOENT)
			wrong++;
		if (before >= 500U && error != 0)
			wrong++;
	}
	CHECK(wrong == 0U);
	g_test_clock = 1700000000LL;
	acct_close(&acct);
	srv_free(&srv);
}

struct hash_race_ctx {
	struct test_acct *acct;
	uint64_t file;
	int mode; /* 0: write_changed, 1: drop, 2: became */
};

static void
hash_race_hook(
	void *arg)
{
	struct hash_race_ctx *rc;

	rc = arg;
	if (rc->mode == 0) {
		struct cl_write upd;

		memset(&upd, 0, sizeof(upd));
		upd.file = rc->file;
		upd.parent = "root";
		upd.name = "renamed-in-hash.txt";
		upd.modified = -1;
		CHECK(cl_store_write_changed(rc->acct->store, &upd) == 0);
	} else if (rc->mode == 1) {
		CHECK(cl_store_drop(rc->acct->store, rc->file, CL_WHY_DISCARDED) == 0);
	} else if (rc->mode == 2) {
		CHECK(cl_store_became(rc->acct->store, "new-race-2", "srv-race-2", "v1") == 0);
	}
}

static void
acct_hash_with_hook_cb(
	int descriptor,
	uint64_t size,
	struct ol_cancel *cancel,
	char version[513],
	char sha256[65],
	int *error)
{
	(void)descriptor;
	(void)size;
	(void)cancel;
	(void)version;
	(void)sha256;
	(void)error;
}

/* Test 9: finish step 5 stop + sender settles first, cancel mid-hash, races during hash. */
static void
test_finish_cancel_and_races(
	const char *base)
{
	char dir[512];
	struct crash_step_ctx ctx;
	struct test_acct acct;
	int fd;
	struct cl_write w;
	struct cl_store_result res;
	uint64_t uf;
	int rcnt;
	struct ol_cancel *cancel;
	struct ol_change ch;
	int count_make;
	int count_content;
	uint64_t after;

	/* 9a: kill after finish step 5 (finish_after_add), run sender, reopen & finish -> no second MAKE. */
	memset(&ctx, 0, sizeof(ctx));
	make_fresh_dir(base, "f5_kill", ctx.dir, sizeof(ctx.dir));
	ctx.boot = "boot1";
	acct_open(&acct, ctx.dir, &ctx.srv, "boot1", 0U);
	CHECK(cl_store_create(acct.store, "new-f5", "root", "f5.txt", &fd, &w) == 0);
	write_all_fd(fd, "step5-data", 10U);
	(void)close(fd);
	ctx.file_num = w.file;
	cl_write_clear(&w);
	acct_close(&acct);

	run_forked_kill("finish_after_add", 0, child_finish_fn, &ctx);

	/* Reopens, runs sender so MAKE settles onto service, then finishes unfinished k/w. */
	acct_open(&acct, ctx.dir, &ctx.srv, "boot1", 0U);
	acct_run_sender(&acct);
	rcnt = 0;
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
	CHECK(cl_store_unfinished(acct.store, &uf) == 0);
	CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == 0);

	count_make = 0;
	count_content = 0;
	after = 0ULL;
	for (;;) {
		memset(&ch, 0, sizeof(ch));
		if (ol_queue_next(acct.queue, NULL, after, &ch) == ENOENT)
			break;
		after = ch.seq;
		if (strcmp(ch.object, "new-f5") == 0) {
			if (ch.op == CL_MAKE)
				count_make++;
			if (ch.op == CL_CONTENT)
				count_content++;
		}
		ol_change_clear(&ch);
	}
	CHECK(count_make == 0 && count_content <= 1);
	acct_close(&acct);
	srv_free(&ctx.srv);

	/* 9a2: kill after finish step 5, reopen BEFORE sender settles -> finish skips add (made == 0). */
	memset(&ctx, 0, sizeof(ctx));
	make_fresh_dir(base, "f5_kill_queued", ctx.dir, sizeof(ctx.dir));
	ctx.boot = "boot1";
	acct_open(&acct, ctx.dir, &ctx.srv, "boot1", 0U);
	CHECK(cl_store_create(acct.store, "new-f5q", "root", "f5q.txt", &fd, &w) == 0);
	write_all_fd(fd, "step5-queued", 12U);
	(void)close(fd);
	ctx.file_num = w.file;
	cl_write_clear(&w);
	acct_close(&acct);

	run_forked_kill("finish_after_add", 0, child_finish_fn, &ctx);

	acct_open(&acct, ctx.dir, &ctx.srv, "boot1", 0U);
	rcnt = 0;
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
	CHECK(cl_store_unfinished(acct.store, &uf) == 0);
	CHECK(cl_store_finish(acct.store, uf, 0, NULL, &res) == 0);
	CHECK(res.made == 0);
	count_make = 0;
	after = 0ULL;
	for (;;) {
		memset(&ch, 0, sizeof(ch));
		if (ol_queue_next(acct.queue, NULL, after, &ch) == ENOENT)
			break;
		after = ch.seq;
		if (strcmp(ch.object, "new-f5q") == 0 && ch.op == CL_MAKE)
			count_make++;
		ol_change_clear(&ch);
	}
	CHECK(count_make == 1);
	acct_close(&acct);
	srv_free(&ctx.srv);

	/* 9b: cancel mid-hash -> reopen & write new bytes -> finish delivers only final bytes. */
	make_fresh_dir(base, "cancel_hash", dir, sizeof(dir));
	memset(&ctx.srv, 0, sizeof(ctx.srv));
	acct_open(&acct, dir, &ctx.srv, "boot1", 0U);
	rcnt = 0;
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
	CHECK(cl_store_create(acct.store, "new-can", "root", "can.txt", &fd, &w) == 0);
	write_all_fd(fd, "first-try", 9U);
	(void)close(fd);
	cancel = NULL;
	CHECK(ol_cancel_new(&cancel) == 0);
	ol_cancel_set(cancel);
	CHECK(cl_store_finish(acct.store, w.file, 0, cancel, &res) == ECANCELED);
	ol_cancel_free(cancel);

	CHECK(cl_store_open_write(acct.store, w.file, &fd, &rcnt) == 0);
	write_all_fd(fd, "second-final-try", 16U);
	(void)close(fd);
	CHECK(cl_store_finish(acct.store, w.file, 0, NULL, &res) == 0);
	acct_run_sender(&acct);
	CHECK(content_exists_anywhere(&acct, "new-can", "second-final-try", 16U) != 0);
	cl_write_clear(&w);
	acct_close(&acct);
	srv_free(&ctx.srv);

	/* 9c: write_changed, drop, became during step 1 (hash). */
	(void)acct_hash_with_hook_cb;
	{
		int mode;

		for (mode = 0; mode < 3; mode++) {
			char sub[32];
			struct hash_race_ctx rc;
			const char *obj;

			(void)snprintf(sub, sizeof(sub), "race_%d", mode);
			make_fresh_dir(base, sub, dir, sizeof(dir));
			memset(&ctx.srv, 0, sizeof(ctx.srv));
			acct_open(&acct, dir, &ctx.srv, "boot1", 0U);
			CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
			obj = mode == 2 ? "new-race-2" : "new-race";
			CHECK(cl_store_create(acct.store, obj, "root", "r.txt", &fd, &w) == 0);
			write_all_fd(fd, "race-bytes", 10U);
			(void)close(fd);
			rc.acct = &acct;
			rc.file = w.file;
			rc.mode = mode;
			/* Applies the concurrent change right before step 2 re-reads k/w. */
			hash_race_hook(&rc);
			if (mode == 1) {
				CHECK(cl_store_finish(acct.store, w.file, 0, NULL, &res) == ENOENT);
			} else {
				CHECK(cl_store_finish(acct.store, w.file, 0, NULL, &res) == 0);
				if (mode == 2)
					CHECK(strcmp(res.object, "srv-race-2") == 0);
			}
			cl_write_clear(&w);
			acct_close(&acct);
			srv_free(&ctx.srv);
		}
	}
}

struct became_kill_ctx {
	char dir[512];
	struct fake_service srv;
};

static void
child_became_fn(
	void *arg)
{
	struct became_kill_ctx *c;
	struct test_acct acct;

	c = arg;
	acct_open(&acct, c->dir, &c->srv, "boot1", 0U);
	CHECK(cl_store_became(acct.store, "new-dir-1", "srv-dir-1", "v1") == 0);
	acct_close(&acct);
}
#endif

struct tsan_worker_ctx {
	struct test_acct *acct;
	int id;
};

static void *
tsan_worker_fn(
	void *arg)
{
	struct tsan_worker_ctx *tc;
	int i;

	tc = arg;
	for (i = 0; i < 40; i++) {
		char obj[64];
		int fd;
		struct cl_write w;
		struct cl_store_result res;
		struct cl_copy copy;
		struct cl_ranges rng;
		char ver[513], sha[65];

		(void)snprintf(obj, sizeof(obj), "new-t%d-%d", tc->id, i);
		fd = -1;
		memset(&w, 0, sizeof(w));
		CHECK(cl_store_create(tc->acct->store, obj, "root", "t.txt", &fd, &w) == 0);
		write_all_fd(fd, obj, strlen(obj));
		(void)close(fd);
		CHECK(cl_store_finish(tc->acct->store, w.file, 0, NULL, &res) == 0);
		cl_write_clear(&w);

		(void)snprintf(obj, sizeof(obj), "copy-t%d-%d", tc->id, i);
		compute_hashes_buf("abc", 3U, ver, sha);
		CHECK(cl_store_new_copy(tc->acct->store, obj, ver, 3U, &fd, &copy) == 0);
		write_all_fd(fd, "abc", 3U);
		(void)close(fd);
		memset(&rng, 0, sizeof(rng));
		rng.whole = 1U;
		CHECK(cl_store_filled(tc->acct->store, obj, copy.file, &rng, sha) == 0);
		cl_store_hold(tc->acct->store, copy.file, 1);
		cl_store_hold(tc->acct->store, copy.file, 0);
		CHECK(cl_store_forget(tc->acct->store, obj, copy.file) == 0);
		cl_copy_clear(&copy);
	}
	return NULL;
}

/* Test 10: became commit kill, 10 GiB recover < 1s, and 2-thread TSan concurrency. */
static void
test_became_perf_tsan(
	const char *base,
	int tsan_only)
{
	char dir[512];
	struct fake_service srv;
	struct test_acct acct;
	pthread_t th1, th2;
	struct tsan_worker_ctx c1, c2;
	int rcnt;

#ifndef TSAN_ONLY
	if (tsan_only == 0) {
		struct became_kill_ctx bctx;
		int fd1, fd2, fd3, fd_c;
		struct cl_write w1, w2, w3, check_w;
		struct cl_copy copy;
		struct timespec t0, t1;
		double elapsed;
		char p[PATH_MAX];
		uint64_t stray_f, stray_sz;
		size_t at;

		/* 10a: became kill before and after commit. */
		memset(&bctx, 0, sizeof(bctx));
		make_fresh_dir(base, "bec_kill", bctx.dir, sizeof(bctx.dir));
		acct_open(&acct, bctx.dir, &bctx.srv, "boot1", 0U);
		CHECK(cl_store_new_copy(acct.store, "new-dir-1", "v1", 0U, &fd_c, &copy) == 0);
		(void)close(fd_c);
		cl_copy_clear(&copy);
		CHECK(cl_store_create(acct.store, "new-dir-1", "root", "d1", &fd1, &w1) == 0);
		(void)close(fd1);
		CHECK(cl_store_create(acct.store, "child-1", "new-dir-1", "c1", &fd2, &w2) == 0);
		(void)close(fd2);
		{
			struct cl_write as;

			memset(&as, 0, sizeof(as));
			as.object = "rep-1";
			as.base = "";
			as.parent = "root";
			as.name = "d1";
			as.replaces = "new-dir-1";
			as.modified = -1;
			CHECK(cl_store_truncate(acct.store, &as, &fd3, &w3) == 0);
			(void)close(fd3);
		}
		acct_close(&acct);

		run_forked_kill("became_before_commit", 0, child_became_fn, &bctx);
		acct_open(&acct, bctx.dir, &bctx.srv, "boot1", 0U);
		CHECK(cl_store_copy(acct.store, "new-dir-1", &copy) == 0);
		cl_copy_clear(&copy);
		CHECK(cl_store_became(acct.store, "new-dir-1", "srv-dir-1", "v1") == 0);
		acct_close(&acct);

		acct_open(&acct, bctx.dir, &bctx.srv, "boot1", 0U);
		CHECK(cl_store_copy(acct.store, "srv-dir-1", &copy) == 0);
		cl_copy_clear(&copy);
		CHECK(cl_store_write(acct.store, w1.file, &check_w) == 0);
		CHECK(strcmp(check_w.object, "srv-dir-1") == 0 && strcmp(check_w.base, "v1") == 0);
		cl_write_clear(&check_w);
		CHECK(cl_store_write(acct.store, w2.file, &check_w) == 0);
		CHECK(strcmp(check_w.parent, "srv-dir-1") == 0);
		cl_write_clear(&check_w);
		CHECK(cl_store_write(acct.store, w3.file, &check_w) == 0);
		CHECK(strcmp(check_w.replaces, "srv-dir-1") == 0);
		cl_write_clear(&check_w);
		cl_write_clear(&w1);
		cl_write_clear(&w2);
		cl_write_clear(&w3);
		acct_close(&acct);

		/* 10b: 10 GiB sparse k/w + 10 GiB sparse stray -> recover < 1.0 s. */
		make_fresh_dir(base, "perf_10g", dir, sizeof(dir));
		memset(&srv, 0, sizeof(srv));
		acct_open(&acct, dir, &srv, "boot1", 0U);
		CHECK(cl_store_create(acct.store, "obj-10g", "root", "big.bin", &fd1, &w1) == 0);
		CHECK(ftruncate(fd1, (off_t)(10ULL * 1024ULL * 1024ULL * 1024ULL)) == 0);
		(void)close(fd1);
		cl_write_clear(&w1);
		(void)snprintf(p, sizeof(p), "%s/edit/%016llx", dir, 0x0000000100009999ULL);
		fd2 = open(p, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		CHECK(fd2 >= 0);
		CHECK(ftruncate(fd2, (off_t)(10ULL * 1024ULL * 1024ULL * 1024ULL)) == 0);
		(void)close(fd2);
		acct_close(&acct);

		acct_open(&acct, dir, &srv, "boot1", 0U);
		CHECK(clock_gettime(CLOCK_MONOTONIC, &t0) == 0);
		CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
		CHECK(clock_gettime(CLOCK_MONOTONIC, &t1) == 0);
		elapsed = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
		CHECK(elapsed < 1.0);
		at = 0U;
		CHECK(cl_store_strays(acct.store, &at, &stray_f, &stray_sz) == 0);
		CHECK(stray_sz == 10ULL * 1024ULL * 1024ULL * 1024ULL);
		acct_close(&acct);
		srv_free(&srv);
	}
#else
	(void)tsan_only;
#endif

	/* 10c: 2 threads touching distinct objects concurrently. */
	make_fresh_dir(base, "tsan_2th", dir, sizeof(dir));
	memset(&srv, 0, sizeof(srv));
	acct_open(&acct, dir, &srv, "boot1", 0U);
	rcnt = 0;
	CHECK(cl_store_recover(acct.store, restored_cb, &rcnt) == 0);
	c1.acct = &acct;
	c1.id = 1;
	c2.acct = &acct;
	c2.id = 2;
	CHECK(pthread_create(&th1, NULL, tsan_worker_fn, &c1) == 0);
	CHECK(pthread_create(&th2, NULL, tsan_worker_fn, &c2) == 0);
	CHECK(pthread_join(th1, NULL) == 0);
	CHECK(pthread_join(th2, NULL) == 0);
	acct_close(&acct);
	srv_free(&srv);
}

int
main(
	int argc,
	char **argv)
{
	const char *mode;
	const char *dir;

	if (argc < 3) {
		fprintf(stderr, "usage: %s <all|tsan|rescue-names|rescue-refused|rescue-together> <workdir>\n", argv[0]);
		return 2;
	}
	mode = argv[1];
	dir = argv[2];
	(void)mkdir(dir, 0700);

	if (strcmp(mode, "tsan") == 0) {
		test_became_perf_tsan(dir, 1);
		printf("cloud-store-tsan: PASS\n");
		return 0;
	}

#ifndef TSAN_ONLY
	/* The rescue's scenarios alone. */
	if (strncmp(mode, "rescue-", 7U) == 0) {
		if (strcmp(mode, "rescue-names") == 0)
			test_rescue_names(dir);
		if (strcmp(mode, "rescue-refused") == 0)
			test_rescue_refused(dir);
		if (strcmp(mode, "rescue-together") == 0)
			test_rescue_together(dir);
		printf("cloud-store: PASS (%s)\n", mode);
		return 0;
	}
	test_crash_tables(dir);
	test_no_space_at_each_step(dir);
	test_same_mark_other_bytes(dir);
	test_two_writers(dir);
	test_power_lost_after_saved_by_rename(dir);
	test_removed_there_while_writing_here(dir);
	test_store_lost_stray_given_up(dir);
	test_rescue_names(dir);
	test_rescue_refused(dir);
	test_rescue_together(dir);
	test_random_and_eviction(dir);
	test_room_value(dir);
	test_room_order(dir);
	test_finish_cancel_and_races(dir);
	test_became_perf_tsan(dir, 0);
#endif

	if (g_test_failures != 0) {
		printf("cloud-store: FAIL (%d)\n", g_test_failures);
		return 1;
	}
	printf("cloud-store: PASS\n");
	return 0;
}
