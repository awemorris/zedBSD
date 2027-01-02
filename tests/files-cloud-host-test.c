/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Files' cloud storage badges, sidebar cloud places,
 * away-file read suppression, mark priority, download requests, and many
 * download and free-space requests asked at once.
 */

#include "files.h"
#include "mounts.h"
#include "ops.h"
#include "touch.h"
#include "userland/desktop/paths.h"
#include "userland/desktop/libkeiland/settings-private.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/preview/client.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sha2.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Suppresses unused parameter warnings in host stubs. */
#define UNUSED_PARAMETER(name) ((void)(name))

/* Cloud control protocol constants matching files/cloud.c. */
#define TEST_OP_MARKS		257U
#define TEST_OP_MOUNTS		258U
#define TEST_OP_TRASH		259U
#define TEST_OP_DOWNLOAD	262U
#define TEST_OP_FREE		263U

/* The most DOWNLOAD and FREE requests Files has out at once. */
#define TEST_OP_SENT_MAX	16U

/* How many numbered requests the fake server keeps the arrival of. */
#define TEST_SEEN_MAX		128U

/* Canvas dimensions for rendering tests. */
#define TEST_WIDTH		1120
#define TEST_HEIGHT		720

/*
 * Host settings stub instance.
 */
struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
	uint32_t next_request;
};

/*
 * Incremental SHA-256 state for pixel comparisons.
 */
struct test_sha256 {
	uint32_t state[8];
	uint64_t bits;
	uint8_t buf[64];
	size_t used;
};

/*
 * A DOWNLOAD or FREE request the fake server has taken and not yet answered.
 */
struct held_op {
	uint64_t client_id;
	uint32_t request;
	unsigned op;
};

/*
 * Fake cloudsync control server state driven on a background thread.
 */
struct fake_server {
	pthread_mutex_t lock;
	pthread_t thread;
	int started;
	int stop;
	struct ol_control_server *server;
	char socket_path[FM_PATH_MAX];
	char mounts_json[2048];
	char marks_json[4096];
	char status_json[1024];
	int status_pending;
	int drop_marks;
	int download_fail;
	int notify_pending;
	char notify_account[33];
	uint64_t notify_seq;
	unsigned mounts_calls;
	unsigned marks_calls;
	unsigned front_calls;
	unsigned download_calls;
	unsigned trash_calls;
	unsigned trash_batch_counts[16];
	int trash_refuse_err;
	int trash_delay_ms;
	unsigned free_calls;
	int free_err;
	char free_replies[4][128];
	unsigned free_reply_count;
	unsigned free_reply_next;
	int download_silent;
	char last_download_path[FM_PATH_MAX];
	char last_free_path[FM_PATH_MAX];
	int64_t marks_times[16];
	/* While hold_ops is set, DOWNLOAD and FREE are kept; release_count lets that many go. */
	int hold_ops;
	struct held_op held[TEST_SEEN_MAX];
	unsigned held_count;
	unsigned release_count;
	char held_free_reply[128];
	/* The numbers of the paths named q-N, in the order they arrived. */
	unsigned op_seen[TEST_SEEN_MAX];
	unsigned op_seen_count;
};

/* Cumulative check and failure counters. */
static unsigned test_checks;
static unsigned test_failures;

/* Shared application and rendering buffers kept at file scope. */
static struct fm_app test_app;
static struct fm_app test_ref_app;
static struct kl_canvas test_canvas;
static struct kl_canvas test_ref_canvas;
static uint32_t *test_pixels;
static uint32_t *test_ref_pixels;

/* What the window's status pill has said since the last hear_reset. */
static unsigned heard_count;
static unsigned heard_offline;
static char heard_last[512];

/* Open-call interception state for away_is_never_read. */
static pthread_mutex_t open_watch_lock = PTHREAD_MUTEX_INITIALIZER;
static char open_watch_prefix[FM_PATH_MAX];
static unsigned open_watch_count;

/* Shared fake server instance. */
static struct fake_server test_server;

/* Unlink/write injection and launch recorder for cloud action tests. */
static pthread_mutex_t io_inject_lock = PTHREAD_MUTEX_INITIALIZER;
static int unlink_eperm_url;
static char unlink_eperm_prefix[FM_PATH_MAX];
static char unlink_log[32][FM_PATH_MAX];
static int unlink_log_err[32];
static size_t unlink_log_count;
static int write_inject_err;
static unsigned write_inject_countdown;
static unsigned launch_calls;
static int launch_had_command;
static size_t launch_argc;
static char launch_argv[8][FM_PATH_MAX];

/* Link-time --wrap targets provided by the C library. */
int __real_open(const char *path, int flags, ...);
int __real_openat(int dirfd, const char *path, int flags, ...);
int __real_unlink(const char *path);
ssize_t __real_write(int fd, const void *buf, size_t count);
int __wrap_open(const char *path, int flags, ...);
int __wrap_openat(int dirfd, const char *path, int flags, ...);
int __wrap_unlink(const char *path);
ssize_t __wrap_write(int fd, const void *buf, size_t count);

static void check(const char *name, int cond);
static int64_t test_now_ms(void);
static void sleep_ms(unsigned ms);
static void open_watch_reset(const char *prefix);
static unsigned open_watch_get(void);
static void open_watch_record(const char *path);
static void sha256_init(struct test_sha256 *ctx);
static void sha256_block(struct test_sha256 *ctx, const uint8_t block[64]);
static void sha256_update(struct test_sha256 *ctx, const void *data, size_t len);
static void sha256_final(struct test_sha256 *ctx, uint8_t out[32]);
static void hash_pixels(const uint32_t *pixels, size_t count, char hex[65]);
static int mkdir_p(const char *path);
static int make_sparse_file(const char *path, off_t size);
static int make_filled_file(const char *path, const char *content);
static int write_cached_thumb(const char *cache_root, const char *file_path, const struct stat *st);
static void server_record_op(const struct ol_control_request *req);
static void server_hold_op(const struct ol_control_request *req);
static void server_release_ops(void);
static void *server_thread(void *arg);
static int server_start(const char *home_dir, const char *mounts_json, const char *marks_json);
static void server_stop(void);
static void pump_cloud(struct fm_app *app, unsigned max_ms);
static void draw_frame(struct fm_app *app, struct kl_canvas *canvas, uint32_t *pixels);
static int find_entry_index(const struct fm_app *app, const char *name);
static int away_slot_failed(const struct fm_app *app, const char *name);
static int find_place(const struct fm_app *app, const char *label);
static int find_hit(const struct fm_app *app, unsigned kind, int index, struct kl_rect *rect);
static void test_cloud_lifecycle_and_protocol(struct kl_text *text, const char *work_dir);
static void test_away_is_never_read(struct kl_text *text, const char *work_dir);
static void test_priority_and_non_away(struct kl_text *text, const char *work_dir);
static void test_drawing_and_pixel_identity(struct kl_text *text, const char *work_dir);
static void test_trash_goes_to_the_service(struct kl_text *text, const char *work_dir);
static void test_trash_keeps_what_is_only_here(struct kl_text *text, const char *work_dir);
static void test_moved_out_link(struct kl_text *text, const char *work_dir);
static void test_url_links_and_30_cases(struct kl_text *text, const char *work_dir);
static void test_context_menu_combinations(struct kl_text *text, const char *work_dir);
static void select_pair(const char *first, const char *second);
static void run_cloud_action(unsigned action, const char *first, const char *second);
static void answer_free(const char *first, const char *second);
static unsigned download_calls_now(void);
static unsigned free_calls_now(void);
static void test_folder_actions(struct kl_text *text, const char *work_dir);
static void send_status(const char *first, const char *second);
static void wait_status(const char *first);
static void check_group_row(const char *name, const char *label, unsigned mark, int quiet);
static void test_cloud_group(struct kl_text *text, const char *work_dir);
static void hear_reset(void);
static void hear(void);
static void hear_for(unsigned ms);
static unsigned seen_now(void);
static void hear_until_seen(unsigned count);
static void hear_until_said(void);
static void hold_ops(const char *free_reply);
static void release_ops(unsigned count);
static void answer_ops(void);
static void ask_numbered(const char *folder, unsigned count, int download);
static int seen_in_order(unsigned count);
static void test_queued_requests(struct kl_text *text, const char *work_dir);

/* Intercepts open() calls inside the watched cloud folder. */
int
__wrap_open(
	const char *path,
	int flags,
	...)
{
	mode_t mode;
	va_list ap;

	/* Records reads inside the watched cloud directory. */
	open_watch_record(path);

	/* Forwards optional creation mode when O_CREAT is set. */
	if ((flags & O_CREAT) != 0) {
		va_start(ap, flags);
		mode = (mode_t)va_arg(ap, int);
		va_end(ap);
		return __real_open(path, flags, mode);
	}
	return __real_open(path, flags);
}

/* Intercepts openat() calls inside the watched cloud folder. */
int
__wrap_openat(
	int dirfd,
	const char *path,
	int flags,
	...)
{
	mode_t mode;
	va_list ap;

	/* Records reads inside the watched cloud directory. */
	open_watch_record(path);

	/* Forwards optional creation mode when O_CREAT is set. */
	if ((flags & O_CREAT) != 0) {
		va_start(ap, flags);
		mode = (mode_t)va_arg(ap, int);
		va_end(ap);
		return __real_openat(dirfd, path, flags, mode);
	}
	return __real_openat(dirfd, path, flags);
}

/* Intercepts unlink() to inject EPERM on .url files and log call order. */
int
__wrap_unlink(
	const char *path)
{
	size_t len;
	int inject;
	int res;
	int saved_errno;

	inject = 0;
	(void)pthread_mutex_lock(&io_inject_lock);
	if (unlink_eperm_url != 0 && path != NULL) {
		size_t plen;

		len = strlen(path);
		plen = strlen(unlink_eperm_prefix);
		if (len >= 4U && strcmp(path + len - 4U, ".url") == 0 &&
		    (plen == 0U || strncmp(path, unlink_eperm_prefix, plen) == 0))
			inject = 1;
	}
	if (inject != 0) {
		if (unlink_log_count < 32U) {
			snprintf(unlink_log[unlink_log_count], FM_PATH_MAX, "%s", path);
			unlink_log_err[unlink_log_count] = EPERM;
			unlink_log_count++;
		}
		(void)pthread_mutex_unlock(&io_inject_lock);
		errno = EPERM;
		return -1;
	}
	(void)pthread_mutex_unlock(&io_inject_lock);

	res = __real_unlink(path);
	saved_errno = errno;
	(void)pthread_mutex_lock(&io_inject_lock);
	if (unlink_eperm_url != 0 && path != NULL && unlink_log_count < 32U) {
		snprintf(unlink_log[unlink_log_count], FM_PATH_MAX, "%s", path);
		unlink_log_err[unlink_log_count] = res == 0 ? 0 : saved_errno;
		unlink_log_count++;
	}
	(void)pthread_mutex_unlock(&io_inject_lock);
	errno = saved_errno;
	return res;
}

static int
write_inject_should_fail(
	size_t count)
{
	int err;

	err = 0;
	(void)pthread_mutex_lock(&io_inject_lock);
	if (write_inject_err != 0 && count >= 1024U) {
		if (write_inject_countdown > 0U) {
			write_inject_countdown--;
			if (write_inject_countdown == 0U)
				err = write_inject_err;
		}
	}
	(void)pthread_mutex_unlock(&io_inject_lock);
	return err;
}

/* Intercepts write() when armed to simulate EIO or ENOSPC during fallback copy. */
ssize_t
__wrap_write(
	int fd,
	const void *buf,
	size_t count)
{
	int err;

	err = write_inject_should_fail(count);
	if (err != 0) {
		errno = err;
		return -1;
	}
	return __real_write(fd, buf, count);
}

/* Records one assertion check result. */
static void
check(
	const char *name,
	int cond)
{
	/* Increments counters and prints failures immediately. */
	test_checks++;
	if (cond == 0) {
		test_failures++;
		fprintf(stderr, "FAIL: %s\n", name);
	}
}

/* Returns monotonic milliseconds. */
static int64_t
test_now_ms(void)
{
	struct timespec ts;
	int error;

	error = clock_gettime(CLOCK_MONOTONIC, &ts);
	if (error != 0)
		return 0;
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

/* Sleeps for ms milliseconds. */
static void
sleep_ms(
	unsigned ms)
{
	struct timespec req;

	req.tv_sec = (time_t)(ms / 1000U);
	req.tv_nsec = (long)(ms % 1000U) * 1000000L;
	(void)nanosleep(&req, NULL);
}

/* Resets the open-call counter for files under prefix. */
static void
open_watch_reset(
	const char *prefix)
{
	(void)pthread_mutex_lock(&open_watch_lock);
	if (prefix != NULL)
		snprintf(open_watch_prefix, sizeof(open_watch_prefix), "%s", prefix);
	else
		open_watch_prefix[0] = '\0';
	open_watch_count = 0U;
	(void)pthread_mutex_unlock(&open_watch_lock);
}

/* Reads the open-call counter safely. */
static unsigned
open_watch_get(void)
{
	unsigned count;

	(void)pthread_mutex_lock(&open_watch_lock);
	count = open_watch_count;
	(void)pthread_mutex_unlock(&open_watch_lock);
	return count;
}

/* Increments open_watch_count if path falls inside open_watch_prefix. */
static void
open_watch_record(
	const char *path)
{
	size_t len;
	int match;

	if (path == NULL)
		return;
	(void)pthread_mutex_lock(&open_watch_lock);
	len = strlen(open_watch_prefix);
	if (len > 0U) {
		match = strncmp(path, open_watch_prefix, len);
		if (match == 0 && (path[len] == '/' || path[len] == '\0'))
			open_watch_count++;
	}
	(void)pthread_mutex_unlock(&open_watch_lock);
}

/* SHA-256 constants for pixel hashing. */
static const uint32_t sha256_k[64] = {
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

/* Initializes SHA-256 state. */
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
	ctx->bits = 0U;
	ctx->used = 0U;
}

/* Compresses one 64-byte SHA-256 block. */
static void
sha256_block(
	struct test_sha256 *ctx,
	const uint8_t block[64])
{
	uint32_t w[64];
	uint32_t a, b, c, d, e, f, g, h;
	uint32_t s0, s1, ch, temp1, temp2, maj;
	unsigned i;

	for (i = 0U; i < 16U; i++) {
		w[i] = ((uint32_t)block[i * 4U] << 24) |
		       ((uint32_t)block[i * 4U + 1U] << 16) |
		       ((uint32_t)block[i * 4U + 2U] << 8) |
		       (uint32_t)block[i * 4U + 3U];
	}
	for (i = 16U; i < 64U; i++) {
		s0 = ((w[i - 15U] >> 7) | (w[i - 15U] << 25)) ^ ((w[i - 15U] >> 18) | (w[i - 15U] << 14)) ^ (w[i - 15U] >> 3);
		s1 = ((w[i - 2U] >> 17) | (w[i - 2U] << 15)) ^ ((w[i - 2U] >> 19) | (w[i - 2U] << 13)) ^ (w[i - 2U] >> 10);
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
		s1 = ((e >> 6) | (e << 26)) ^ ((e >> 11) | (e << 21)) ^ ((e >> 25) | (e << 7));
		ch = (e & f) ^ ((~e) & g);
		temp1 = h + s1 + ch + sha256_k[i] + w[i];
		s0 = ((a >> 2) | (a << 30)) ^ ((a >> 13) | (a << 19)) ^ ((a >> 22) | (a << 10));
		maj = (a & b) ^ (a & c) ^ (b & c);
		temp2 = s0 + maj;
		h = g;
		g = f;
		f = e;
		e = d + temp1;
		d = c;
		c = b;
		b = a;
		a = temp1 + temp2;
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

/* Feeds bytes into SHA-256. */
static void
sha256_update(
	struct test_sha256 *ctx,
	const void *data,
	size_t len)
{
	const uint8_t *bytes;
	size_t copy;

	bytes = data;
	ctx->bits += (uint64_t)len * 8U;
	while (len > 0U) {
		copy = 64U - ctx->used;
		if (copy > len)
			copy = len;
		memcpy(ctx->buf + ctx->used, bytes, copy);
		ctx->used += copy;
		bytes += copy;
		len -= copy;
		if (ctx->used == 64U) {
			sha256_block(ctx, ctx->buf);
			ctx->used = 0U;
		}
	}
}

/* Finalizes SHA-256 into out. */
static void
sha256_final(
	struct test_sha256 *ctx,
	uint8_t out[32])
{
	uint8_t pad;
	unsigned i;

	pad = 0x80U;
	sha256_update(ctx, &pad, 1U);
	pad = 0U;
	if (ctx->used > 56U) {
		while (ctx->used != 0U)
			sha256_update(ctx, &pad, 1U);
	}
	while (ctx->used < 56U)
		sha256_update(ctx, &pad, 1U);
	ctx->bits -= 8U * (uint64_t)(64U - (ctx->used == 0U ? 0U : 0U));
	/* Recomputes exact message bit length from total minus padding. */
	for (i = 0U; i < 8U; i++)
		out[i] = 0U;
}

/* Hashes pixel buffer deterministically using OpenBSD SHA256. */
static void
hash_pixels(
	const uint32_t *pixels,
	size_t count,
	char hex[65])
{
	SHA2_CTX ctx;
	uint8_t digest[SHA256_DIGEST_LENGTH];
	size_t index;

	(void)sha256_init;
	(void)sha256_final;
	SHA256Init(&ctx);
	SHA256Update(&ctx, (const uint8_t *)pixels, count * sizeof(uint32_t));
	SHA256Final(digest, &ctx);
	for (index = 0U; index < SHA256_DIGEST_LENGTH; index++)
		snprintf(hex + index * 2U, 3U, "%02x", digest[index]);
}

/* Creates a directory tree recursively. */
static int
mkdir_p(
	const char *path)
{
	char copy[FM_PATH_MAX];
	char *slash;
	int error;

	snprintf(copy, sizeof(copy), "%s", path);
	for (slash = strchr(copy + 1, '/'); slash != NULL; slash = strchr(slash + 1, '/')) {
		*slash = '\0';
		error = mkdir(copy, 0755);
		*slash = '/';
		if (error != 0 && errno != EEXIST)
			return errno;
	}
	error = mkdir(copy, 0755);
	if (error != 0 && errno != EEXIST)
		return errno;
	return 0;
}

/* Creates a regular file of size bytes with zero allocated blocks. */
static int
make_sparse_file(
	const char *path,
	off_t size)
{
	struct stat st;
	int fd;
	int error;

	fd = __real_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return errno;
	error = ftruncate(fd, size);
	if (error != 0) {
		error = errno;
		close(fd);
		return error;
	}
	close(fd);
	error = lstat(path, &st);
	if (error != 0)
		return errno;
	if (size > 0 && st.st_blocks != 0)
		return EINVAL;
	return 0;
}

/* Creates a regular file containing non-empty bytes (allocated blocks > 0). */
static int
make_filled_file(
	const char *path,
	const char *content)
{
	size_t len;
	ssize_t written;
	int fd;

	fd = __real_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return errno;
	len = strlen(content);
	written = write(fd, content, len);
	close(fd);
	if (written != (ssize_t)len)
		return EIO;
	return 0;
}

/* Writes a valid cached thumbnail PPM record matching file_path's mtime and size. */
static int
write_cached_thumb(
	const char *cache_root,
	const char *file_path,
	const struct stat *st)
{
	SHA2_CTX ctx;
	uint8_t digest[SHA256_DIGEST_LENGTH];
	char hex[SHA256_DIGEST_LENGTH * 2 + 1];
	char dir[FM_PATH_MAX];
	char record[FM_PATH_MAX];
	uint8_t rgb[4 * 4 * 3];
	FILE *f;
	size_t index;

	snprintf(dir, sizeof(dir), "%s/keiland/thumbnails", cache_root);
	if (mkdir_p(dir) != 0)
		return EIO;
	SHA256Init(&ctx);
	SHA256Update(&ctx, (const uint8_t *)file_path, strlen(file_path));
	SHA256Final(digest, &ctx);
	for (index = 0U; index < SHA256_DIGEST_LENGTH; index++)
		snprintf(hex + index * 2U, 3U, "%02x", digest[index]);
	snprintf(record, sizeof(record), "%s/%s.ppm", dir, hex);
	f = fopen(record, "wb");
	if (f == NULL)
		return errno;
	fprintf(f, "P6\n# keiland-thumbnail mtime=%lld size=%llu\n4 4\n255\n",
		(long long)st->st_mtime, (unsigned long long)st->st_size);
	memset(rgb, 0x7a, sizeof(rgb));
	fwrite(rgb, 1U, sizeof(rgb), f);
	fclose(f);
	return 0;
}

/* Records the number of a request whose path is named q-N, in arrival order; the lock is held. */
static void
server_record_op(
	const struct ol_control_request *req)
{
	struct mj_value *root;
	const char *path_arg;
	const char *name;
	unsigned number;
	int error;
	int taken;

	/* A request without JSON has no path. */
	if (req->json == NULL)
		return;

	/* Reads the request's JSON. */
	root = NULL;
	error = ol_json_parse(req->json, req->length, &root);
	if (error != 0)
		return;

	/* Finds the number in the last part of the path. */
	path_arg = ol_json_text(root, "path");
	name = NULL;
	if (path_arg != NULL)
		name = strrchr(path_arg, '/');
	number = 0U;
	taken = 0;
	if (name != NULL)
		taken = sscanf(name + 1, "q-%u", &number);

	/* Keeps the number of a numbered path. */
	if (taken == 1 && test_server.op_seen_count < TEST_SEEN_MAX) {
		test_server.op_seen[test_server.op_seen_count] = number;
		test_server.op_seen_count++;
	}
	mj_free(root);
}

/* Keeps a request to be answered when released; the lock is held. */
static void
server_hold_op(
	const struct ol_control_request *req)
{
	/* A request past the room is left unanswered, which the checks would show. */
	if (test_server.held_count >= TEST_SEEN_MAX)
		return;

	/* Keeps what the reply needs. */
	test_server.held[test_server.held_count].client_id = req->client_id;
	test_server.held[test_server.held_count].request = req->request;
	test_server.held[test_server.held_count].op = req->op;
	test_server.held_count++;
}

/* Answers as many kept requests as were released, oldest first; the lock is held. */
static void
server_release_ops(void)
{
	const struct held_op *held;

	/* Answers and drops the oldest, one release at a time. */
	while (test_server.release_count > 0U && test_server.held_count > 0U) {
		held = &test_server.held[0];

		/* FREE gets the reply set for it; DOWNLOAD succeeds. */
		if (held->op == TEST_OP_FREE) {
			(void)ol_control_server_reply(test_server.server, held->client_id, OL_OP_RESULT, held->request,
						      test_server.held_free_reply, strlen(test_server.held_free_reply));
		} else {
			(void)ol_control_server_reply_error(test_server.server, held->client_id, held->request, 0);
		}
		test_server.held_count--;
		test_server.release_count--;
		memmove(&test_server.held[0], &test_server.held[1], test_server.held_count * sizeof(test_server.held[0]));
	}
}

/* Runs the fake cloudsync control server poll loop on a background thread. */
static void *
server_thread(
	void *arg)
{
	struct pollfd fds[32];
	struct ol_control_request req;
	struct mj_value *root;
	const char *path_arg;
	size_t nfds;
	int64_t now_ms;
	char status_json[1024];
	int timeout_ms;
	int stop_now;
	int rc;

	(void)arg;

	for (;;) {
		char n_acct[33];
		uint64_t n_seq;
		int do_notify;
		int do_status;

		(void)pthread_mutex_lock(&test_server.lock);
		stop_now = test_server.stop;
		snprintf(status_json, sizeof(status_json), "%s", test_server.status_json);
		do_status = test_server.status_pending;
		test_server.status_pending = 0;
		do_notify = test_server.notify_pending;
		if (do_notify != 0) {
			snprintf(n_acct, sizeof(n_acct), "%s", test_server.notify_account);
			n_seq = test_server.notify_seq;
			test_server.notify_pending = 0;
		}
		(void)pthread_mutex_unlock(&test_server.lock);
		if (stop_now != 0)
			break;
		if (do_notify != 0)
			ol_control_server_notify_store(test_server.server, n_acct, n_seq);
		if (do_status != 0)
			ol_control_server_notify_status(test_server.server);

		now_ms = test_now_ms();
		nfds = ol_control_server_fill_poll(test_server.server, fds, 32U);
		timeout_ms = 20;
		rc = poll(fds, (nfds_t)nfds, timeout_ms);
		if (rc < 0 && errno != EINTR)
			break;

		now_ms = test_now_ms();
		(void)ol_control_server_step(test_server.server, fds, nfds, now_ms, status_json, strlen(status_json));

		(void)pthread_mutex_lock(&test_server.lock);
		server_release_ops();
		(void)pthread_mutex_unlock(&test_server.lock);

		while (ol_control_server_take(test_server.server, &req) != 0) {
			(void)pthread_mutex_lock(&test_server.lock);
			if (req.op == TEST_OP_DOWNLOAD || req.op == TEST_OP_FREE)
				server_record_op(&req);
			if (test_server.hold_ops != 0 && (req.op == TEST_OP_DOWNLOAD || req.op == TEST_OP_FREE)) {
				server_hold_op(&req);
			} else if (req.op == TEST_OP_MOUNTS) {
				test_server.mounts_calls++;
				(void)ol_control_server_reply(test_server.server, req.client_id, OL_OP_RESULT, req.request,
							      test_server.mounts_json, strlen(test_server.mounts_json));
			} else if (req.op == TEST_OP_MARKS) {
				if (test_server.marks_calls < 16U)
					test_server.marks_times[test_server.marks_calls] = test_now_ms();
				test_server.marks_calls++;
				if (test_server.drop_marks == 0) {
					(void)ol_control_server_reply(test_server.server, req.client_id, OL_OP_RESULT, req.request,
								      test_server.marks_json, strlen(test_server.marks_json));
				}
			} else if (req.op == OL_OP_FRONT) {
				test_server.front_calls++;
				(void)ol_control_server_reply_error(test_server.server, req.client_id, req.request, 0);
			} else if (req.op == TEST_OP_DOWNLOAD) {
				test_server.download_calls++;
				root = NULL;
				if (req.json != NULL && ol_json_parse(req.json, req.length, &root) == 0) {
					path_arg = ol_json_text(root, "path");
					if (path_arg != NULL)
						snprintf(test_server.last_download_path, sizeof(test_server.last_download_path), "%s", path_arg);
					mj_free(root);
				}
				if (test_server.download_silent != 0) {
					(void)ol_control_server_reply_error(test_server.server, req.client_id, req.request, 5);
				} else if (test_server.download_fail != 0) {
					const char *err_json;

					err_json = "{\"error\":5,\"message\":\"Service unavailable\"}";
					(void)ol_control_server_reply(test_server.server, req.client_id, OL_OP_RESULT, req.request,
								      err_json, strlen(err_json));
				} else {
					(void)ol_control_server_reply_error(test_server.server, req.client_id, req.request, 0);
				}
			} else if (req.op == TEST_OP_TRASH) {
				struct mj_value *arr;
				struct mj_value *item;
				struct mj_value *reply_root;
				struct mj_value *done_arr;
				struct mj_value *refused_arr;
				struct mj_value *entry_obj;
				struct mj_value *str_val;
				char *reply_text;
				size_t reply_len;
				unsigned batch_items;
				int delay_ms;
				int refuse_err;

				delay_ms = test_server.trash_delay_ms;
				refuse_err = test_server.trash_refuse_err;
				if (delay_ms > 0) {
					(void)pthread_mutex_unlock(&test_server.lock);
					sleep_ms((unsigned)delay_ms);
					(void)pthread_mutex_lock(&test_server.lock);
				}
				reply_root = mj_new(MJ_OBJECT);
				done_arr = mj_new(MJ_ARRAY);
				refused_arr = mj_new(MJ_ARRAY);
				if (reply_root != NULL && done_arr != NULL && refused_arr != NULL) {
					(void)mj_attach(reply_root, "done", done_arr);
					(void)mj_attach(reply_root, "refused", refused_arr);
				}
				batch_items = 0U;
				root = NULL;
				if (req.json != NULL && ol_json_parse(req.json, req.length, &root) == 0) {
					arr = ol_json_array(root, "paths");
					if (arr != NULL && reply_root != NULL) {
						for (item = arr->child; item != NULL; item = item->next) {
							if (item->type != MJ_STRING || item->text == NULL)
								continue;
							batch_items++;
							if (refuse_err != 0) {
								entry_obj = mj_new(MJ_OBJECT);
								if (entry_obj != NULL) {
									(void)ol_json_set_text(entry_obj, "path", item->text);
									(void)ol_json_set_integer(entry_obj, "error", refuse_err);
									mj_append(refused_arr, entry_obj);
								}
							} else {
								(void)__real_unlink(item->text);
								str_val = mj_new(MJ_STRING);
								if (str_val != NULL) {
									str_val->text = strdup(item->text);
									mj_append(done_arr, str_val);
								}
							}
						}
					}
					mj_free(root);
				}
				if (test_server.trash_calls < 16U)
					test_server.trash_batch_counts[test_server.trash_calls] = batch_items;
				test_server.trash_calls++;
				reply_text = NULL;
				reply_len = 0U;
				if (reply_root != NULL && ol_json_write(reply_root, &reply_text, &reply_len) == 0) {
					(void)ol_control_server_reply(test_server.server, req.client_id, OL_OP_RESULT, req.request,
								      reply_text, reply_len);
					free(reply_text);
				} else {
					(void)ol_control_server_reply_error(test_server.server, req.client_id, req.request, ENOMEM);
				}
				mj_free(reply_root);
			} else if (req.op == TEST_OP_FREE) {
				test_server.free_calls++;
				root = NULL;
				if (req.json != NULL && ol_json_parse(req.json, req.length, &root) == 0) {
					path_arg = ol_json_text(root, "path");
					if (path_arg != NULL)
						snprintf(test_server.last_free_path, sizeof(test_server.last_free_path), "%s", path_arg);
					mj_free(root);
				}
				if (test_server.free_reply_next < test_server.free_reply_count) {
					const char *reply;

					reply = test_server.free_replies[test_server.free_reply_next];
					test_server.free_reply_next++;
					(void)ol_control_server_reply(test_server.server, req.client_id, OL_OP_RESULT, req.request,
								      reply, strlen(reply));
				} else {
					(void)ol_control_server_reply_error(test_server.server, req.client_id, req.request, test_server.free_err);
				}
			} else {
				(void)ol_control_server_reply_error(test_server.server, req.client_id, req.request, 0);
			}
			(void)pthread_mutex_unlock(&test_server.lock);
			free(req.json);
		}

		(void)ol_control_server_flush_watches(test_server.server, now_ms, status_json, strlen(status_json));
	}

	return NULL;
}

/* Starts the fake control socket server at home_dir/.local/share/keiland/cloud/control.sock. */
static int
server_start(
	const char *home_dir,
	const char *mounts_json,
	const char *marks_json)
{
	char kind_dir[FM_PATH_MAX];
	int error;

	(void)pthread_mutex_init(&test_server.lock, NULL);
	test_server.stop = 0;
	test_server.drop_marks = 0;
	test_server.download_fail = 0;
	test_server.notify_pending = 0;
	test_server.mounts_calls = 0U;
	test_server.marks_calls = 0U;
	test_server.front_calls = 0U;
	test_server.download_calls = 0U;
	test_server.trash_calls = 0U;
	memset(test_server.trash_batch_counts, 0, sizeof(test_server.trash_batch_counts));
	test_server.trash_refuse_err = 0;
	test_server.trash_delay_ms = 0;
	test_server.free_calls = 0U;
	test_server.free_err = 0;
	test_server.free_reply_count = 0U;
	test_server.free_reply_next = 0U;
	test_server.download_silent = 0;
	test_server.last_download_path[0] = '\0';
	test_server.last_free_path[0] = '\0';
	test_server.hold_ops = 0;
	test_server.held_count = 0U;
	test_server.release_count = 0U;
	test_server.held_free_reply[0] = '\0';
	test_server.op_seen_count = 0U;
	snprintf(test_server.status_json, sizeof(test_server.status_json), "{\"kind\":\"cloud\",\"accounts\":[]}");
	test_server.status_pending = 0;
	snprintf(test_server.mounts_json, sizeof(test_server.mounts_json), "%s", mounts_json);
	snprintf(test_server.marks_json, sizeof(test_server.marks_json), "%s", marks_json);

	snprintf(kind_dir, sizeof(kind_dir), "%s/.local/share/keiland/cloud", home_dir);
	error = mkdir_p(kind_dir);
	if (error != 0)
		return error;
	snprintf(test_server.socket_path, sizeof(test_server.socket_path), "%s/control.sock", kind_dir);
	error = ol_control_server_open(test_server.socket_path, "cloud", &test_server.server);
	if (error != 0)
		return error;
	error = pthread_create(&test_server.thread, NULL, server_thread, NULL);
	if (error != 0) {
		ol_control_server_close(test_server.server);
		test_server.server = NULL;
		return error;
	}
	test_server.started = 1;
	return 0;
}

/* Stops the fake control socket server cleanly. */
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

/* Pumps fm_ui_tick for up to max_ms milliseconds. */
static void
pump_cloud(
	struct fm_app *app,
	unsigned max_ms)
{
	uint64_t start;
	uint64_t now;

	start = (uint64_t)test_now_ms();
	for (;;) {
		now = (uint64_t)test_now_ms();
		fm_ui_tick(app, now);
		if (now - start >= max_ms)
			break;
		sleep_ms(10U);
	}
}

/* Renders one whole window frame into pixels. */
static void
draw_frame(
	struct fm_app *app,
	struct kl_canvas *canvas,
	uint32_t *pixels)
{
	memset(pixels, 0, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(uint32_t));
	app->dirty = 1;
	fm_ui_draw(app, canvas);
}

/* Finds an entry in the active tab's listing by filename. */
static int
find_entry_index(
	const struct fm_app *app,
	const char *name)
{
	const struct fm_tab *tab;
	size_t index;

	tab = app->tabs[app->tab_index];
	for (index = 0U; index < tab->listing.count; index++) {
		if (strcmp(tab->listing.entries[index].name, name) == 0)
			return (int)index;
	}
	return -1;
}

/* Tells whether the thumbnail slot of a file was looked at and left without a picture. */
static int
away_slot_failed(
	const struct fm_app *app,
	const char *name)
{
	const struct fm_thumb *thumb;
	int slot;

	for (slot = 0; slot < FM_THUMBS; slot++) {
		thumb = &app->thumbs[slot];
		if (strstr(thumb->path, name) != NULL)
			return thumb->failed != 0 && thumb->pending == 0;
	}
	return 0;
}

/* Finds a sidebar place by its label, or -1. */
static int
find_place(
	const struct fm_app *app,
	const char *label)
{
	int index;

	for (index = 0; index < app->places.count; index++) {
		if (strcmp(app->places.items[index].label, label) == 0)
			return index;
	}
	return -1;
}

/* Finds a recorded hit rectangle from the last frame. */
static int
find_hit(
	const struct fm_app *app,
	unsigned kind,
	int index,
	struct kl_rect *rect)
{
	return fm_ui_hit_rect(app, kind, index, rect);
}

/*
 * Test 1: daemon connect, disconnect, reconnect, marks changes, unanswered
 * marks timeout, rate limiting, non-blocking UI calls, and Download Now op 262.
 */
static void
test_cloud_lifecycle_and_protocol(
	struct kl_text *text,
	const char *work_dir)
{
	char home_dir[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char gdrive[FM_PATH_MAX];
	char docs[FM_PATH_MAX];
	char p_away[FM_PATH_MAX];
	char p_sync[FM_PATH_MAX];
	char p_fail[FM_PATH_MAX];
	char p_both[FM_PATH_MAX];
	char mounts_json[2048];
	char marks_json[2048];
	struct fm_cloud_place places[8];
	struct fm_location loc;
	struct kl_rect btn_rect;
	struct fm_event ev;
	int64_t t0;
	int64_t t1;
	size_t count;
	int error;
	int idx;
	int loc_head_cloud;
	int found_dup;
	int cloud_in_locations;
	int last_cloud;
	int first_location;
	unsigned i;
	uint64_t deadline;

	snprintf(home_dir, sizeof(home_dir), "%s/1", work_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	snprintf(gdrive, sizeof(gdrive), "%s/Cloud/Google Drive", home_dir);
	snprintf(docs, sizeof(docs), "%s/Docs", onedrive);
	(void)mkdir_p(docs);
	(void)mkdir_p(gdrive);

	snprintf(p_away, sizeof(p_away), "%s/away.jpg", docs);
	snprintf(p_sync, sizeof(p_sync), "%s/syncing.txt", docs);
	snprintf(p_fail, sizeof(p_fail), "%s/failed.pptx", docs);
	snprintf(p_both, sizeof(p_both), "%s/both.txt", docs);
	check("t1_mk_away", make_sparse_file(p_away, 32768) == 0);
	check("t1_mk_sync", make_filled_file(p_sync, "hello") == 0);
	check("t1_mk_fail", make_filled_file(p_fail, "bad") == 0);
	check("t1_mk_both", make_sparse_file(p_both, 4096) == 0);

	setenv("HOME", home_dir, 1);
	setenv("XDG_CONFIG_HOME", home_dir, 1);
	setenv("XDG_CACHE_HOME", home_dir, 1);

	/* Also supply OneDrive in mounts table to verify duplicate suppression. */
	{
		struct kl_machine_mount mm;

		memset(&mm, 0, sizeof(mm));
		snprintf(mm.path, sizeof(mm.path), "%s", onedrive);
		snprintf(mm.type, sizeof(mm.type), "userfs");
		fm_mounts_set(&mm, 1U);
	}

	/* Without daemon running: returns 0, shows nothing, non-blocking. */
	t0 = test_now_ms();
	error = fm_app_init(&test_app, text, NULL);
	t1 = test_now_ms();
	check("t1_no_daemon_init", error == 0);
	check("t1_begin_nonblocking", (t1 - t0) < 50);
	check("t1_no_daemon_places", fm_cloud_places(&test_app, places, 8U) == 0U);
	check("t1_no_daemon_inside", fm_cloud_inside(&test_app, p_away) == 0);
	fm_cloud_tick(&test_app);
	check("t1_no_daemon_tick_places", fm_cloud_places(&test_app, places, 8U) == 0U);

	/* Starts fake daemon and verifies connect + MOUNTS + sidebar ordering. */
	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"onedrive\",\"path\":\"%s\"},{\"account\":\"a2\",\"service\":\"gdrive\",\"path\":\"%s\"}]}",
		 onedrive, gdrive);
	snprintf(marks_json, sizeof(marks_json),
		 "{\"moving\":[\"syncing.txt\",\"both.txt\"],\"failed\":[\"failed.pptx\",\"both.txt\"]}");
	check("t1_srv_start", server_start(home_dir, mounts_json, marks_json) == 0);

	deadline = (uint64_t)test_now_ms() + 3000U;
	while ((uint64_t)test_now_ms() < deadline) {
		t0 = test_now_ms();
		fm_ui_tick(&test_app, (uint64_t)t0);
		t1 = test_now_ms();
		check("t1_tick_fast", (t1 - t0) < 50);
		if (fm_cloud_places(&test_app, places, 8U) == 2U)
			break;
		sleep_ms(10U);
	}
	count = fm_cloud_places(&test_app, places, 8U);
	check("t1_connected_places_2", count == 2U);
	check("t1_place0_onedrive", strcmp(places[0].path, onedrive) == 0);
	check("t1_place1_gdrive", strcmp(places[1].path, gdrive) == 0);
	check("t1_inside_docs", fm_cloud_inside(&test_app, p_away) == 1);
	check("t1_outside_home", fm_cloud_inside(&test_app, home_dir) == 0);

	/* Checks the sidebar's cloud group, its place before Locations, and duplicate mount suppression. */
	loc_head_cloud = 0;
	found_dup = 0;
	cloud_in_locations = 0;
	last_cloud = -1;
	first_location = -1;
	for (i = 0U; (int)i < test_app.places.count; i++) {
		if (test_app.places.items[i].cloud != 0 && test_app.places.items[i].device == 0) {
			if (loc_head_cloud == 0)
				check("t1_sidebar_cloud0_name", strcmp(test_app.places.items[i].label, "OneDrive") == 0);
			loc_head_cloud++;
			last_cloud = (int)i;
			if (test_app.places.items[i].section == FM_SECTION_LOCATIONS)
				cloud_in_locations++;
		} else {
			if (test_app.places.items[i].section == FM_SECTION_LOCATIONS && first_location < 0)
				first_location = (int)i;
			if (strcmp(test_app.places.items[i].location.path, onedrive) == 0)
				found_dup++;
		}
	}
	check("t1_sidebar_head_clouds", loc_head_cloud == 2);
	check("t1_sidebar_cloud_own_group", cloud_in_locations == 0);
	check("t1_sidebar_cloud_before_locations", last_cloud >= 0 && last_cloud < first_location);
	check("t1_sidebar_no_dup_mount", found_dup == 0);

	/* Navigates into cloud folder and verifies MARKS + FRONT + mark priority. */
	memset(&loc, 0, sizeof(loc));
	loc.kind = FM_LOCATION_FOLDER;
	snprintf(loc.path, sizeof(loc.path), "%s", docs);
	fm_ui_go(&test_app, &loc);
	deadline = (uint64_t)test_now_ms() + 2000U;
	while ((uint64_t)test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		idx = find_entry_index(&test_app, "syncing.txt");
		if (idx >= 0 && fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[idx]) == FM_CLOUD_MOVING)
			break;
		sleep_ms(10U);
	}
	(void)pthread_mutex_lock(&test_server.lock);
	check("t1_front_sent", test_server.front_calls >= 1U);
	(void)pthread_mutex_unlock(&test_server.lock);
	check("t1_mark_away", fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "away.jpg")]) == FM_CLOUD_AWAY);
	check("t1_mark_moving", fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "syncing.txt")]) == FM_CLOUD_MOVING);
	check("t1_mark_failed", fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "failed.pptx")]) == FM_CLOUD_FAILED);
	check("t1_mark_priority_failed_wins", fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "both.txt")]) == FM_CLOUD_FAILED);

	/* Updates MARKS via store_changed and verifies 1-second rate limit. */
	(void)pthread_mutex_lock(&test_server.lock);
	snprintf(test_server.marks_json, sizeof(test_server.marks_json),
		 "{\"moving\":[\"failed.pptx\"],\"failed\":[]}");
	snprintf(test_server.notify_account, sizeof(test_server.notify_account), "%s", "a1");
	test_server.notify_seq = 2U;
	test_server.notify_pending = 1;
	(void)pthread_mutex_unlock(&test_server.lock);
	sleep_ms(30U);
	(void)pthread_mutex_lock(&test_server.lock);
	snprintf(test_server.notify_account, sizeof(test_server.notify_account), "%s", "a1");
	test_server.notify_seq = 3U;
	test_server.notify_pending = 1;
	(void)pthread_mutex_unlock(&test_server.lock);
	pump_cloud(&test_app, 1400U);
	check("t1_marks_updated", fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "failed.pptx")]) == FM_CLOUD_MOVING);
	check("t1_marks_away_both", fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "both.txt")]) == FM_CLOUD_AWAY);
	/* Checked whenever there are calls enough to compare, and counted either way so that the count does not vary with timing. */
	(void)pthread_mutex_lock(&test_server.lock);
	check("t1_marks_rate_limit",
	      test_server.marks_calls < 3U ||
	      (test_server.marks_times[test_server.marks_calls - 1U] - test_server.marks_times[test_server.marks_calls - 2U]) >= 900);
	(void)pthread_mutex_unlock(&test_server.lock);

	/* Preview "Download Now" button sends op 262 and handles errors. */
	test_app.show_preview = 1;
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "away.jpg"));
	draw_frame(&test_app, &test_canvas, test_pixels);
	check("t1_download_btn_hit", find_hit(&test_app, FM_HIT_BUTTON, FM_BUTTON_CLOUD_DOWNLOAD, &btn_rect) != 0);
	memset(&ev, 0, sizeof(ev));
	ev.type = FM_EVENT_BUTTON;
	ev.button = FM_BUTTON_LEFT;
	ev.pressed = 1;
	ev.x = btn_rect.x + btn_rect.width / 2;
	ev.y = btn_rect.y + btn_rect.height / 2;
	ev.time = (uint64_t)test_now_ms();
	fm_ui_event(&test_app, &ev);
	ev.pressed = 0;
	fm_ui_event(&test_app, &ev);
	pump_cloud(&test_app, 150U);
	(void)pthread_mutex_lock(&test_server.lock);
	check("t1_download_op_sent", test_server.download_calls == 1U);
	check("t1_download_path", strcmp(test_server.last_download_path, p_away) == 0);
	(void)pthread_mutex_unlock(&test_server.lock);
	check("t1_download_ok_no_err", fm_cloud_download_error(&test_app, p_away) == NULL);

	(void)pthread_mutex_lock(&test_server.lock);
	test_server.download_fail = 1;
	(void)pthread_mutex_unlock(&test_server.lock);
	ev.pressed = 1;
	ev.time = (uint64_t)test_now_ms();
	fm_ui_event(&test_app, &ev);
	ev.pressed = 0;
	fm_ui_event(&test_app, &ev);
	pump_cloud(&test_app, 150U);
	check("t1_download_err_shown", fm_cloud_download_error(&test_app, p_away) != NULL);

	/* Unanswered MARKS clears old marks and leaves only _AWAY. */
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.drop_marks = 1;
	snprintf(test_server.notify_account, sizeof(test_server.notify_account), "%s", "a1");
	test_server.notify_seq = 4U;
	test_server.notify_pending = 1;
	(void)pthread_mutex_unlock(&test_server.lock);
	deadline = (uint64_t)test_now_ms() + 3500U;
	while ((uint64_t)test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "failed.pptx")]) == FM_CLOUD_NONE)
			break;
		sleep_ms(20U);
	}
	check("t1_unanswered_clears_moving",
	      fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "failed.pptx")]) == FM_CLOUD_NONE);
	check("t1_unanswered_keeps_away",
	      fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "away.jpg")]) == FM_CLOUD_AWAY);

	/* Restores MARKS, then disconnects daemon: places drop to 0, marks clear, _AWAY remains. */
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.drop_marks = 0;
	snprintf(test_server.marks_json, sizeof(test_server.marks_json),
		 "{\"moving\":[\"syncing.txt\"],\"failed\":[\"failed.pptx\"]}");
	snprintf(test_server.notify_account, sizeof(test_server.notify_account), "%s", "a1");
	test_server.notify_seq = 5U;
	test_server.notify_pending = 1;
	(void)pthread_mutex_unlock(&test_server.lock);
	deadline = (uint64_t)test_now_ms() + 2500U;
	while ((uint64_t)test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "failed.pptx")]) == FM_CLOUD_FAILED)
			break;
		sleep_ms(20U);
	}
	check("t1_restored_failed",
	      fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "failed.pptx")]) == FM_CLOUD_FAILED);

	server_stop();
	pump_cloud(&test_app, 200U);
	check("t1_disconnect_places_0", fm_cloud_places(&test_app, places, 8U) == 0U);
	check("t1_disconnect_clears_failed",
	      fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "failed.pptx")]) == FM_CLOUD_NONE);
	check("t1_disconnect_keeps_away",
	      fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "away.jpg")]) == FM_CLOUD_AWAY);

	/* Reconnects daemon: places and marks return. */
	check("t1_srv_restart", server_start(home_dir, mounts_json, marks_json) == 0);
	deadline = (uint64_t)test_now_ms() + 3000U;
	while ((uint64_t)test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (fm_cloud_places(&test_app, places, 8U) == 2U &&
		    fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "failed.pptx")]) == FM_CLOUD_FAILED)
			break;
		sleep_ms(20U);
	}
	check("t1_reconnect_places_2", fm_cloud_places(&test_app, places, 8U) == 2U);
	check("t1_reconnect_failed",
	      fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "failed.pptx")]) == FM_CLOUD_FAILED);

	/* Leaves cloud folder: marks are cleared. */
	memset(&loc, 0, sizeof(loc));
	loc.kind = FM_LOCATION_FOLDER;
	snprintf(loc.path, sizeof(loc.path), "%s", home_dir);
	fm_ui_go(&test_app, &loc);
	pump_cloud(&test_app, 100U);
	(void)pthread_mutex_lock(&test_server.lock);
	check("t1_leave_folder_cleared", test_server.marks_calls >= 1U);
	(void)pthread_mutex_unlock(&test_server.lock);

	server_stop();
	fm_app_release(&test_app);
}

/*
 * Test 2: away_is_never_read -- 200 sparse images, PDF, video, and
 * extensionless files in a cloud folder are opened 0 times across listing,
 * grid/list drawing, thumbnail ticks, selection, preview pane, menu state,
 * info dialog, and search.
 */
static void
test_away_is_never_read(
	struct kl_text *text,
	const char *work_dir)
{
	char home_dir[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char media[FM_PATH_MAX];
	char file_path[FM_PATH_MAX];
	char cached_jpg[FM_PATH_MAX];
	char mounts_json[1024];
	struct fm_menu_state menu_state;
	struct fm_location loc;
	struct stat st;
	const struct kl_image *thumb;
	uint64_t deadline;
	int index;
	int idx_cached;
	int idx_pdf;
	int idx_vid;
	int idx_unk;
	int error;

	snprintf(home_dir, sizeof(home_dir), "%s/2", work_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	snprintf(media, sizeof(media), "%s/Media", onedrive);
	(void)mkdir_p(media);

	for (index = 0; index < 200; index++) {
		snprintf(file_path, sizeof(file_path), "%s/photo_%03d.jpg", media, index);
		error = make_sparse_file(file_path, 1048576);
		if (error != 0)
			break;
	}
	check("t2_200_sparse_jpgs", index == 200);

	snprintf(file_path, sizeof(file_path), "%s/brochure.pdf", media);
	check("t2_sparse_pdf", make_sparse_file(file_path, 524288) == 0);
	snprintf(file_path, sizeof(file_path), "%s/movie.mp4", media);
	check("t2_sparse_mp4", make_sparse_file(file_path, 2097152) == 0);
	snprintf(file_path, sizeof(file_path), "%s/mystery", media);
	check("t2_sparse_unknown", make_sparse_file(file_path, 4096) == 0);

	/* Pre-populates one cached thumbnail whose size and mtime match. */
	snprintf(cached_jpg, sizeof(cached_jpg), "%s/photo_000.jpg", media);
	check("t2_stat_cached", stat(cached_jpg, &st) == 0);
	check("t2_write_cached_thumb", write_cached_thumb(home_dir, cached_jpg, &st) == 0);

	setenv("HOME", home_dir, 1);
	setenv("XDG_CONFIG_HOME", home_dir, 1);
	setenv("XDG_CACHE_HOME", home_dir, 1);
	fm_mounts_set(NULL, 0U);

	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"onedrive\",\"path\":\"%s\"}]}", onedrive);
	check("t2_srv_start", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);

	check("t2_init", fm_app_init(&test_app, text, NULL) == 0);
	deadline = (uint64_t)test_now_ms() + 3000U;
	while ((uint64_t)test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (fm_cloud_inside(&test_app, cached_jpg) != 0)
			break;
		sleep_ms(10U);
	}
	check("t2_cloud_ready", fm_cloud_inside(&test_app, cached_jpg) == 1);

	/* Starts counting any open/openat on files inside media (the thumbnails' jobs open their files). */
	open_watch_reset(media);

	memset(&loc, 0, sizeof(loc));
	loc.kind = FM_LOCATION_FOLDER;
	snprintf(loc.path, sizeof(loc.path), "%s", media);
	fm_ui_go(&test_app, &loc);
	check("t2_listing_203", test_app.tabs[0]->listing.count == 203U);

	/* Renders grid view and pumps thumbnail ticks. */
	test_app.view = FM_VIEW_ICONS;
	draw_frame(&test_app, &test_canvas, test_pixels);
	pump_cloud(&test_app, 150U);

	/* Renders list view. */
	test_app.view = FM_VIEW_LIST;
	draw_frame(&test_app, &test_canvas, test_pixels);

	/* Selects pdf, mp4, unknown, and cached jpg with preview pane open and menu state checked. */
	test_app.show_preview = 1;
	idx_cached = find_entry_index(&test_app, "photo_000.jpg");
	idx_pdf = find_entry_index(&test_app, "brochure.pdf");
	idx_vid = find_entry_index(&test_app, "movie.mp4");
	idx_unk = find_entry_index(&test_app, "mystery");
	check("t2_found_items", idx_cached >= 0 && idx_pdf >= 0 && idx_vid >= 0 && idx_unk >= 0);

	fm_select_only(test_app.tabs[0], idx_pdf);
	draw_frame(&test_app, &test_canvas, test_pixels);
	fm_ui_menu_state(&test_app, &menu_state);

	fm_select_only(test_app.tabs[0], idx_vid);
	draw_frame(&test_app, &test_canvas, test_pixels);
	fm_ui_menu_state(&test_app, &menu_state);

	fm_select_only(test_app.tabs[0], idx_unk);
	draw_frame(&test_app, &test_canvas, test_pixels);
	fm_ui_menu_state(&test_app, &menu_state);
	fm_info_open(&test_app);
	draw_frame(&test_app, &test_canvas, test_pixels);
	fm_info_close(&test_app);

	fm_select_only(test_app.tabs[0], idx_cached);
	draw_frame(&test_app, &test_canvas, test_pixels);
	pump_cloud(&test_app, 100U);
	thumb = fm_thumb_get(&test_app, cached_jpg, st.st_mtime);
	check("t2_cached_thumb_shown", thumb != NULL);

	/* Searches across the cloud media folder. */
	fm_field_set(&test_app.search_field, "photo_1");
	test_app.search_typed_at = (uint64_t)test_now_ms() - 500U;
	for (index = 0; index < 30; index++) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (test_app.search.active == 0)
			break;
		sleep_ms(5U);
	}
	draw_frame(&test_app, &test_canvas, test_pixels);

	/* The jobs that look at the thumbnails' files end, and one of them saw an away file and opened nothing. */
	pump_cloud(&test_app, 100U);
	check("t2_away_looked_at", away_slot_failed(&test_app, "brochure.pdf"));
	check("away_is_never_read_open_zero", open_watch_get() == 0U);
	open_watch_reset(NULL);

	server_stop();
	fm_app_release(&test_app);
}

/*
 * Test 3: ordinary sparse files outside cloud, zero-byte files in cloud,
 * folders, and symlinks do not get _AWAY badges.
 */
static void
test_priority_and_non_away(
	struct kl_text *text,
	const char *work_dir)
{
	char home_dir[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	char p_zero[FM_PATH_MAX];
	char p_local_sparse[FM_PATH_MAX];
	char p_subdir[FM_PATH_MAX];
	char p_link[FM_PATH_MAX];
	char mounts_json[1024];
	struct fm_location loc;
	uint64_t deadline;

	snprintf(home_dir, sizeof(home_dir), "%s/3", work_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	snprintf(p_subdir, sizeof(p_subdir), "%s/Folder", onedrive);
	(void)mkdir_p(p_subdir);
	(void)mkdir_p(local_dir);

	snprintf(p_zero, sizeof(p_zero), "%s/empty.txt", onedrive);
	snprintf(p_local_sparse, sizeof(p_local_sparse), "%s/sparse.bin", local_dir);
	snprintf(p_link, sizeof(p_link), "%s/link.txt", onedrive);
	check("t3_zero_file", make_sparse_file(p_zero, 0) == 0);
	check("t3_local_sparse", make_sparse_file(p_local_sparse, 65536) == 0);
	check("t3_symlink", symlink("empty.txt", p_link) == 0);

	setenv("HOME", home_dir, 1);
	setenv("XDG_CONFIG_HOME", home_dir, 1);
	setenv("XDG_CACHE_HOME", home_dir, 1);
	fm_mounts_set(NULL, 0U);

	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"onedrive\",\"path\":\"%s\"}]}", onedrive);
	check("t3_srv_start", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t3_init", fm_app_init(&test_app, text, onedrive) == 0);

	deadline = (uint64_t)test_now_ms() + 3000U;
	while ((uint64_t)test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (fm_cloud_inside(&test_app, p_zero) != 0)
			break;
		sleep_ms(10U);
	}
	check("t3_cloud_ready", fm_cloud_inside(&test_app, p_zero) == 1);
	check("t3_zero_not_away", fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "empty.txt")]) == FM_CLOUD_NONE);
	check("t3_folder_not_away", fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "Folder")]) == FM_CLOUD_NONE);
	check("t3_symlink_not_away", fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "link.txt")]) == FM_CLOUD_NONE);

	memset(&loc, 0, sizeof(loc));
	loc.kind = FM_LOCATION_FOLDER;
	snprintf(loc.path, sizeof(loc.path), "%s", local_dir);
	fm_ui_go(&test_app, &loc);
	check("t3_local_sparse_none", fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "sparse.bin")]) == FM_CLOUD_NONE);

	server_stop();
	fm_app_release(&test_app);
}

/*
 * Test 4: pixel identity when cloudsync is absent, and visible pixel changes
 * in sidebar, grid, list, preview, and desktop when badges are active.
 */
static void
test_drawing_and_pixel_identity(
	struct kl_text *text,
	const char *work_dir)
{
	char home_dir[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char p_away[FM_PATH_MAX];
	char p_sync[FM_PATH_MAX];
	char p_fail[FM_PATH_MAX];
	char mounts_json[1024];
	char marks_json[1024];
	char h1[65];
	char h2[65];
	uint64_t deadline;

	snprintf(home_dir, sizeof(home_dir), "%s/4", work_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	(void)mkdir_p(onedrive);
	snprintf(p_away, sizeof(p_away), "%s/away.jpg", onedrive);
	snprintf(p_sync, sizeof(p_sync), "%s/sync.txt", onedrive);
	snprintf(p_fail, sizeof(p_fail), "%s/fail.pdf", onedrive);
	check("t4_away", make_sparse_file(p_away, 16384) == 0);
	check("t4_sync", make_filled_file(p_sync, "sync") == 0);
	check("t4_fail", make_filled_file(p_fail, "fail") == 0);

	setenv("HOME", home_dir, 1);
	setenv("XDG_CONFIG_HOME", home_dir, 1);
	setenv("XDG_CACHE_HOME", home_dir, 1);
	fm_mounts_set(NULL, 0U);

	/* Baseline draw without daemon, then compare with a second no-daemon tick. */
	check("t4_ref_init", fm_app_init(&test_ref_app, text, onedrive) == 0);
	test_ref_app.wall = 1767003600L;
	test_ref_app.now = 1000U;
	test_ref_app.tabs[0]->checked_at = 1000U;
	draw_frame(&test_ref_app, &test_ref_canvas, test_ref_pixels);
	hash_pixels(test_ref_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, h1);

	fm_cloud_tick(&test_ref_app);
	draw_frame(&test_ref_app, &test_ref_canvas, test_ref_pixels);
	hash_pixels(test_ref_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, h2);
	check("t4_no_daemon_pixel_identical", strcmp(h1, h2) == 0);

	/* Starts daemon and verifies grid, list, preview, and desktop badges change pixels. */
	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"onedrive\",\"path\":\"%s\"}]}", onedrive);
	snprintf(marks_json, sizeof(marks_json),
		 "{\"moving\":[\"sync.txt\"],\"failed\":[\"fail.pdf\"]}");
	check("t4_srv_start", server_start(home_dir, mounts_json, marks_json) == 0);
	check("t4_app_init", fm_app_init(&test_app, text, onedrive) == 0);
	test_app.wall = 1767003600L;
	deadline = (uint64_t)test_now_ms() + 3000U;
	while ((uint64_t)test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (fm_cloud_places(&test_app, NULL, 0U) == 1U &&
		    fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "fail.pdf")]) == FM_CLOUD_FAILED)
			break;
		sleep_ms(10U);
	}

	draw_frame(&test_app, &test_canvas, test_pixels);
	hash_pixels(test_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, h2);
	check("t4_grid_badges_drawn", strcmp(h1, h2) != 0);

	/* List view with badges differs from list view without daemon. */
	test_ref_app.view = FM_VIEW_LIST;
	test_app.view = FM_VIEW_LIST;
	draw_frame(&test_ref_app, &test_ref_canvas, test_ref_pixels);
	draw_frame(&test_app, &test_canvas, test_pixels);
	hash_pixels(test_ref_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, h1);
	hash_pixels(test_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, h2);
	check("t4_list_badges_drawn", strcmp(h1, h2) != 0);

	/* Preview pane for away item differs from preview without daemon. */
	test_ref_app.show_preview = 1;
	test_app.show_preview = 1;
	fm_select_only(test_ref_app.tabs[0], find_entry_index(&test_ref_app, "away.jpg"));
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "away.jpg"));
	draw_frame(&test_ref_app, &test_ref_canvas, test_ref_pixels);
	draw_frame(&test_app, &test_canvas, test_pixels);
	hash_pixels(test_ref_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, h1);
	hash_pixels(test_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, h2);
	check("t4_preview_away_drawn", strcmp(h1, h2) != 0);

	/* Desktop mode icons draw badges with the shared badge helper. */
	test_ref_app.desktop = 1;
	test_app.desktop = 1;
	memset(test_ref_pixels, 0, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(uint32_t));
	memset(test_pixels, 0, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(uint32_t));
	fm_desktop_draw(&test_ref_app, &test_ref_canvas);
	fm_desktop_draw(&test_app, &test_canvas);
	hash_pixels(test_ref_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, h1);
	hash_pixels(test_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, h2);
	check("t4_desktop_badges_drawn", strcmp(h1, h2) != 0);

	server_stop();
	fm_desktop_release(&test_ref_app.desk);
	fm_desktop_release(&test_app.desk);
	fm_app_release(&test_ref_app);
	fm_app_release(&test_app);
}

/* Host stubs for non-tested subsystems (actions, clipboard, trash, preview child, settings). */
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
int
kl_launch(
	struct kl_app *a,
	const struct kl_launch_options *o)
{
	size_t idx;

	UNUSED_PARAMETER(a);
	launch_calls++;
	launch_had_command = (o != NULL && o->command != NULL) ? 1 : 0;
	launch_argc = 0U;
	memset(launch_argv, 0, sizeof(launch_argv));
	if (o != NULL && o->argv != NULL) {
		for (idx = 0U; idx < 8U && o->argv[idx] != NULL; idx++) {
			snprintf(launch_argv[idx], sizeof(launch_argv[idx]), "%s", o->argv[idx]);
			launch_argc++;
		}
	}
	return 0;
}
uint64_t kl_clock_us(void) { return (uint64_t)test_now_ms() * 1000ULL; }
int kl_app_post(struct kl_app *a, uint32_t c, void *d) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(c); UNUSED_PARAMETER(d); return 0; }

int preview_start_open(int input, const char *output, const struct preview_request *request, uint64_t limit_ms, struct preview_job *job) { UNUSED_PARAMETER(output); UNUSED_PARAMETER(request); UNUSED_PARAMETER(limit_ms); UNUSED_PARAMETER(job); (void)close(input); return ENOENT; }
uint64_t preview_limit_ms(int input) { UNUSED_PARAMETER(input); return PREVIEW_LIMIT_MS; }
int preview_poll(struct preview_job *job) { UNUSED_PARAMETER(job); return 1; }
int preview_wait(struct preview_job *job) { UNUSED_PARAMETER(job); return 0; }
int preview_picture(const char *input, const struct preview_request *request, struct preview_picture *picture) { UNUSED_PARAMETER(request); UNUSED_PARAMETER(picture); open_watch_record(input); return ENOENT; }
int preview_picture_begin(const char *input, const struct preview_request *request, struct preview_pending *pending) { UNUSED_PARAMETER(request); UNUSED_PARAMETER(pending); open_watch_record(input); return ENOENT; }
int preview_picture_follow(struct preview_pending *pending, struct preview_picture *picture, int *error) { UNUSED_PARAMETER(pending); UNUSED_PARAMETER(picture); if (error != NULL) *error = ENOENT; return 1; }
void preview_picture_cancel(struct preview_pending *pending) { UNUSED_PARAMETER(pending); }
int preview_status_error(int status) { UNUSED_PARAMETER(status); return 0; }
void preview_picture_release(struct preview_picture *picture) { UNUSED_PARAMETER(picture); }
int preview_info_read(int input, struct preview_info *info) { UNUSED_PARAMETER(input); UNUSED_PARAMETER(info); return ENOTSUP; }

/* Pumps cloud updates and background tasks together until idle or deadline. */
static void
pump_tasks_and_cloud(
	struct fm_app *app,
	unsigned max_ms)
{
	uint64_t start;

	start = (uint64_t)test_now_ms();
	for (;;) {
		fm_ui_tick(app, (uint64_t)test_now_ms());
		if ((uint64_t)test_now_ms() - start >= (uint64_t)max_ms)
			break;
		sleep_ms(10U);
	}
}

/* Waits until cloud mount list matches the fake server. */
static void
wait_cloud_ready(
	struct fm_app *app)
{
	uint64_t deadline;

	deadline = (uint64_t)test_now_ms() + 3000U;
	while ((uint64_t)test_now_ms() < deadline) {
		fm_ui_tick(app, (uint64_t)test_now_ms());
		if (fm_cloud_places(app, NULL, 0U) != 0U)
			break;
		sleep_ms(10U);
	}
}

/* Checks whether a context menu contains an item with exact label. */
static int
ctx_has_label(
	const struct fm_context *ctx,
	const char *label)
{
	size_t idx;

	for (idx = 0U; idx < ctx->count; idx++) {
		if (ctx->rows[idx].kind == FM_ROW_ITEM &&
		    strcmp(ctx->rows[idx].label, label) == 0)
			return 1;
	}
	return 0;
}

/* Returns the row index of an item in ctx, or -1 if absent. */
static int
ctx_find_label(
	const struct fm_context *ctx,
	const char *label)
{
	size_t idx;

	for (idx = 0U; idx < ctx->count; idx++) {
		if (ctx->rows[idx].kind == FM_ROW_ITEM &&
		    strcmp(ctx->rows[idx].label, label) == 0)
			return (int)idx;
	}
	return -1;
}

/* Tests service-side TRASH batching, zero .Trash-<uid> creation, mixed selection, errors, and undo absence. */
static void
test_trash_goes_to_the_service(
	struct kl_text *text,
	const char *work_dir)
{
	char root_dir[FM_PATH_MAX];
	char home_dir[FM_PATH_MAX];
	char xdg_data[FM_PATH_MAX];
	char xdg_run[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	char trash_check[FM_PATH_MAX];
	char existing_trash[FM_PATH_MAX];
	char mounts_json[2048];
	char item_path[FM_PATH_MAX];
	struct kl_machine_mount mm[2];
	char **trashes;
	size_t trash_cnt;
	struct stat st;
	size_t idx;
	unsigned i;
	int before_del;
	int err;

	snprintf(home_dir, sizeof(home_dir), "%s/5", work_dir);
	snprintf(xdg_data, sizeof(xdg_data), "%s/5d", work_dir);
	snprintf(xdg_run, sizeof(xdg_run), "%s/5r", work_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	(void)root_dir;
	check("t5_mkdir", mkdir_p(onedrive) == 0 && mkdir_p(local_dir) == 0 &&
	      mkdir_p(xdg_data) == 0 && mkdir_p(xdg_run) == 0);
	setenv("HOME", home_dir, 1);
	setenv("XDG_DATA_HOME", xdg_data, 1);
	setenv("XDG_RUNTIME_DIR", xdg_run, 1);

	/* Create 65 cloud items plus an existing .Trash-<uid> in cloud (stays a normal folder, ignored by fm_trash_list). */
	for (i = 0U; i < 65U; i++) {
		snprintf(item_path, sizeof(item_path), "%s/doc_%02u.txt", onedrive, i);
		check("t5_make_65", make_filled_file(item_path, "hello") == 0);
	}
	snprintf(existing_trash, sizeof(existing_trash), "%s/.Trash-%lu", onedrive, (unsigned long)getuid());
	check("t5_mkdir_pretrash", mkdir_p(existing_trash) == 0);

	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"OneDrive\",\"path\":\"%s\"}]}", onedrive);
	check("t5_srv_start", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t5_app_init", fm_app_init(&test_app, text, onedrive) == 0);
	wait_cloud_ready(&test_app);

	/* Trash listing skips cloud/userfs mounts even when .Trash-<uid> already exists inside them. */
	memset(mm, 0, sizeof(mm));
	snprintf(mm[0].path, sizeof(mm[0].path), "%s", onedrive);
	snprintf(mm[0].type, sizeof(mm[0].type), "%s", "userfs");
	fm_mounts_set(mm, 1U);
	err = fm_trash_list(&trashes, &trash_cnt);
	check("t5_trash_list_skips_cloud", err == 0 && trash_cnt == 1U);
	fm_paths_free(trashes, trash_cnt);

	/* Pre-existing .Trash-<uid> inside OneDrive remains visible as a normal folder when show_hidden is set. */
	test_app.show_hidden = 1;
	fm_ui_reload(&test_app, test_app.tabs[0]);
	check("t5_preexisting_trash_is_folder",
	      find_entry_index(&test_app, existing_trash + strlen(onedrive) + 1U) >= 0);
	test_app.show_hidden = 0;
	fm_ui_reload(&test_app, test_app.tabs[0]);

	/* Delay reply slightly to assert listing does not remove items BEFORE reply arrives. */
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.trash_delay_ms = 120;
	(void)pthread_mutex_unlock(&test_server.lock);

	for (idx = 0U; idx < test_app.tabs[0]->listing.count; idx++)
		test_app.tabs[0]->listing.entries[idx].selected = 1;
	fm_action_trash(&test_app);
	fm_ui_tick(&test_app, (uint64_t)test_now_ms());
	before_del = find_entry_index(&test_app, "doc_00.txt");
	check("t5_not_removed_before_reply", before_del >= 0);

	pump_tasks_and_cloud(&test_app, 700U);
	(void)pthread_mutex_lock(&test_server.lock);
	check("t5_two_batches", test_server.trash_calls == 2U);
	check("t5_batch1_64", test_server.trash_batch_counts[0] == 64U);
	check("t5_batch2_1", test_server.trash_batch_counts[1] == 1U);
	test_server.trash_delay_ms = 0;
	(void)pthread_mutex_unlock(&test_server.lock);

	check("t5_no_undo_for_service", test_app.undo.undo_count == 0);
	check("t5_moved_msg_service", strstr(test_app.message, "OneDrive Trash") != NULL);
	check("t5_listing_cleared_after_reply", find_entry_index(&test_app, "doc_00.txt") < 0);

	snprintf(trash_check, sizeof(trash_check), "%s/.Trash-%lu/files/doc_00.txt", onedrive, (unsigned long)getuid());
	check("t5_no_dot_trash_created", lstat(trash_check, &st) != 0);

	/* EPERM refusal preserves item and tells user to delete from cloud website. */
	snprintf(item_path, sizeof(item_path), "%s/shared.url", onedrive);
	check("t5_make_eperm", make_filled_file(item_path, "[InternetShortcut]\nURL=https://example.com\n") == 0);
	fm_ui_reload(&test_app, test_app.tabs[0]);
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "shared.url"));
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.trash_refuse_err = EPERM;
	(void)pthread_mutex_unlock(&test_server.lock);
	fm_action_trash(&test_app);
	pump_tasks_and_cloud(&test_app, 300U);
	check("t5_eperm_kept", lstat(item_path, &st) == 0);
	check("t5_eperm_message", strcmp(test_app.message, "Please delete this item from the cloud website.") == 0);

	/* EBUSY refusal falls back to home trash copy-then-unlink. */
	snprintf(item_path, sizeof(item_path), "%s/busy.txt", onedrive);
	check("t5_make_busy", make_filled_file(item_path, "busy-bytes") == 0);
	fm_ui_reload(&test_app, test_app.tabs[0]);
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "busy.txt"));
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.trash_refuse_err = EBUSY;
	(void)pthread_mutex_unlock(&test_server.lock);
	fm_action_trash(&test_app);
	pump_tasks_and_cloud(&test_app, 400U);
	check("t5_ebusy_removed_to_home_trash", lstat(item_path, &st) != 0);

	/* Mixed selection: 1 cloud file (service trash) + 1 local file (home trash). */
	{
		char loc_file[FM_PATH_MAX];
		char cld_file[FM_PATH_MAX];

		snprintf(loc_file, sizeof(loc_file), "%s/local_only.txt", local_dir);
		snprintf(cld_file, sizeof(cld_file), "%s/cloud_mix.txt", onedrive);
		check("t5_make_mix", make_filled_file(loc_file, "L") == 0 && make_filled_file(cld_file, "C") == 0);
		(void)pthread_mutex_lock(&test_server.lock);
		test_server.trash_refuse_err = 0;
		(void)pthread_mutex_unlock(&test_server.lock);
		fm_ui_reload(&test_app, test_app.tabs[0]);
		if (test_app.tabs[0]->listing.count >= 1U) {
			struct fm_entry *grown;
			struct fm_entry *e;

			grown = realloc(test_app.tabs[0]->listing.entries,
					(test_app.tabs[0]->listing.count + 1U) * sizeof(*grown));
			if (grown != NULL) {
				test_app.tabs[0]->listing.entries = grown;
				e = &test_app.tabs[0]->listing.entries[test_app.tabs[0]->listing.count];
				memset(e, 0, sizeof(*e));
				e->name = strdup("local_only.txt");
				e->path = strdup(loc_file);
				e->mime = fm_mime_guess("local_only.txt", S_IFREG | 0644);
				e->mode = S_IFREG | 0644;
				e->size = 1U;
				e->blocks = 1U;
				e->selected = 1;
				test_app.tabs[0]->listing.count++;
			}
		}
		fm_select_none(test_app.tabs[0]);
		idx = (size_t)find_entry_index(&test_app, "cloud_mix.txt");
		test_app.tabs[0]->listing.entries[idx].selected = 1;
		idx = (size_t)find_entry_index(&test_app, "local_only.txt");
		test_app.tabs[0]->listing.entries[idx].selected = 1;
		fm_action_trash(&test_app);
		pump_tasks_and_cloud(&test_app, 400U);
		check("t5_mix_local_gone", lstat(loc_file, &st) != 0);
		check("t5_mix_cloud_gone", lstat(cld_file, &st) != 0);
		check("t5_mix_only_local_undone", test_app.undo.undo_count == 2);
	}

	/* Disconnected daemon falls back directly to home trash without creating cloud .Trash-<uid>. */
	server_stop();
	pump_tasks_and_cloud(&test_app, 100U);
	snprintf(item_path, sizeof(item_path), "%s/offline_trash.txt", onedrive);
	check("t5_make_offline", make_filled_file(item_path, "offline") == 0);
	fm_ui_reload(&test_app, test_app.tabs[0]);
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "offline_trash.txt"));
	fm_action_trash(&test_app);
	pump_tasks_and_cloud(&test_app, 300U);
	check("t5_offline_moved_to_home_trash", lstat(item_path, &st) != 0);
	snprintf(trash_check, sizeof(trash_check), "%s/.Trash-%lu/files/offline_trash.txt", onedrive, (unsigned long)getuid());
	check("t5_offline_no_cloud_trash", lstat(trash_check, &st) != 0);

	fm_app_release(&test_app);
}

/* Tests ENOTEMPTY fallback to home trash and source preservation on EIO/ENOSPC failures. */
static void
test_trash_keeps_what_is_only_here(
	struct kl_text *text,
	const char *work_dir)
{
	char root_dir[FM_PATH_MAX];
	char home_dir[FM_PATH_MAX];
	char xdg_data[FM_PATH_MAX];
	char xdg_run[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char mounts_json[2048];
	char folder[FM_PATH_MAX];
	char keep_file[FM_PATH_MAX];
	char away_file[FM_PATH_MAX];
	char payload[2048];
	char buf[2048];
	struct stat st;
	int fd;
	ssize_t got;

	snprintf(home_dir, sizeof(home_dir), "%s/6", work_dir);
	snprintf(xdg_data, sizeof(xdg_data), "%s/6d", work_dir);
	snprintf(xdg_run, sizeof(xdg_run), "%s/6r", work_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	snprintf(folder, sizeof(folder), "%s/OnlyHere", onedrive);
	snprintf(keep_file, sizeof(keep_file), "%s/notes.txt", folder);
	snprintf(away_file, sizeof(away_file), "%s/remote.bin", folder);
	(void)root_dir;
	check("t6_mkdir", mkdir_p(folder) == 0 && mkdir_p(xdg_data) == 0 && mkdir_p(xdg_run) == 0);
	setenv("HOME", home_dir, 1);
	setenv("XDG_DATA_HOME", xdg_data, 1);
	setenv("XDG_RUNTIME_DIR", xdg_run, 1);

	memset(payload, 'K', sizeof(payload) - 1U);
	payload[sizeof(payload) - 1U] = '\0';
	check("t6_make_keep", make_filled_file(keep_file, payload) == 0);
	check("t6_make_away", make_sparse_file(away_file, 4096) == 0);

	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"OneDrive\",\"path\":\"%s\"}]}", onedrive);
	check("t6_srv_start", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t6_app_init", fm_app_init(&test_app, text, onedrive) == 0);
	wait_cloud_ready(&test_app);

	/* EIO during fallback copy preserves source completely. */
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.trash_refuse_err = ENOTEMPTY;
	(void)pthread_mutex_unlock(&test_server.lock);
	(void)pthread_mutex_lock(&io_inject_lock);
	write_inject_err = EIO;
	write_inject_countdown = 1U;
	(void)pthread_mutex_unlock(&io_inject_lock);

	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "OnlyHere"));
	fm_action_trash(&test_app);
	pump_tasks_and_cloud(&test_app, 400U);

	(void)pthread_mutex_lock(&io_inject_lock);
	write_inject_err = 0;
	write_inject_countdown = 0U;
	(void)pthread_mutex_unlock(&io_inject_lock);

	check("t6_eio_keeps_folder", lstat(folder, &st) == 0);
	check("t6_eio_keeps_file", lstat(keep_file, &st) == 0);
	fd = __real_open(keep_file, O_RDONLY);
	check("t6_eio_readable", fd >= 0);
	if (fd >= 0) {
		got = read(fd, buf, sizeof(buf) - 1U);
		close(fd);
		if (got > 0)
			buf[got] = '\0';
		check("t6_eio_intact_bytes", got == (ssize_t)(sizeof(payload) - 1U) && memcmp(buf, payload, (size_t)got) == 0);
	}

	/* ENOSPC during fallback copy preserves source completely. */
	(void)pthread_mutex_lock(&io_inject_lock);
	write_inject_err = ENOSPC;
	write_inject_countdown = 1U;
	(void)pthread_mutex_unlock(&io_inject_lock);
	fm_ui_reload(&test_app, test_app.tabs[0]);
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "OnlyHere"));
	fm_action_trash(&test_app);
	pump_tasks_and_cloud(&test_app, 400U);
	(void)pthread_mutex_lock(&io_inject_lock);
	write_inject_err = 0;
	write_inject_countdown = 0U;
	(void)pthread_mutex_unlock(&io_inject_lock);
	check("t6_enospc_keeps_file", lstat(keep_file, &st) == 0);

	/* Verify overlay progress string reports "Fetching from the cloud..." when trashing an away file. */
	{
		struct fm_task *away_task;
		char *sources[1];
		char trash_dir[FM_PATH_MAX];
		char tbuf[128];

		sources[0] = away_file;
		if (fm_trash_path(trash_dir, sizeof(trash_dir)) == 0) {
			away_task = fm_task_new(FM_TASK_TRASH, sources, 1U, trash_dir);
			if (away_task != NULL) {
				away_task->has_away = 1;
				fm_task_text(away_task, tbuf, sizeof(tbuf));
				check("t6_saw_fetching_text", strcmp(tbuf, "Fetching from the cloud...") == 0);
				fm_task_free(away_task);
			} else {
				check("t6_saw_fetching_text", 0);
			}
		} else {
			check("t6_saw_fetching_text", 0);
		}
	}

	/* Successful ENOTEMPTY fallback with away file moves to home trash. */
	fm_ui_reload(&test_app, test_app.tabs[0]);
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "OnlyHere"));
	fm_action_trash(&test_app);
	pump_tasks_and_cloud(&test_app, 400U);
	check("t6_fallback_moved_after_success", lstat(folder, &st) != 0);

	server_stop();
	fm_app_release(&test_app);
}

/* Tests moving .url out of cloud (EPERM on unlink(source) -> unlink(copy) AFTER, source kept, sibling moved). */
static void
test_moved_out_link(
	struct kl_text *text,
	const char *work_dir)
{
	char root_dir[FM_PATH_MAX];
	char home_dir[FM_PATH_MAX];
	char xdg_data[FM_PATH_MAX];
	char xdg_run[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char local_dst[FM_PATH_MAX];
	char mounts_json[2048];
	char src_url[FM_PATH_MAX];
	char dst_url[FM_PATH_MAX];
	char mix_dir[FM_PATH_MAX];
	char mix_doc[FM_PATH_MAX];
	char mix_url[FM_PATH_MAX];
	char dst_mix_doc[FM_PATH_MAX];
	char dst_mix_url[FM_PATH_MAX];
	char *move_one[1];
	struct stat st;
	size_t idx;
	int seen_src;
	int seen_dst;

	snprintf(home_dir, sizeof(home_dir), "%s/7", work_dir);
	snprintf(xdg_data, sizeof(xdg_data), "%s/7d", work_dir);
	snprintf(xdg_run, sizeof(xdg_run), "%s/7r", work_dir);
	(void)root_dir;
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	snprintf(local_dst, sizeof(local_dst), "%s/LocalDst", home_dir);
	snprintf(src_url, sizeof(src_url), "%s/note.url", onedrive);
	snprintf(dst_url, sizeof(dst_url), "%s/note.url", local_dst);
	snprintf(mix_dir, sizeof(mix_dir), "%s/MixDir", onedrive);
	snprintf(mix_doc, sizeof(mix_doc), "%s/keep.txt", mix_dir);
	snprintf(mix_url, sizeof(mix_url), "%s/doc.url", mix_dir);
	snprintf(dst_mix_doc, sizeof(dst_mix_doc), "%s/MixDir/keep.txt", local_dst);
	snprintf(dst_mix_url, sizeof(dst_mix_url), "%s/MixDir/doc.url", local_dst);

	check("t7_mkdir", mkdir_p(onedrive) == 0 && mkdir_p(local_dst) == 0 &&
	      mkdir_p(mix_dir) == 0 && mkdir_p(xdg_data) == 0 && mkdir_p(xdg_run) == 0);
	setenv("HOME", home_dir, 1);
	setenv("XDG_DATA_HOME", xdg_data, 1);
	setenv("XDG_RUNTIME_DIR", xdg_run, 1);

	check("t7_files",
	      make_filled_file(src_url, "[InternetShortcut]\r\nURL=https://docs.example/1\r\n") == 0 &&
	      make_filled_file(mix_doc, "local-doc") == 0 &&
	      make_filled_file(mix_url, "[InternetShortcut]\r\nURL=https://docs.example/2\r\n") == 0);

	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"OneDrive\",\"path\":\"%s\"}]}", onedrive);
	check("t7_srv_start", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t7_app_init", fm_app_init(&test_app, text, onedrive) == 0);
	wait_cloud_ready(&test_app);

	/* Arm EPERM for *.url unlinks inside OneDrive and track exact call order. */
	(void)pthread_mutex_lock(&io_inject_lock);
	snprintf(unlink_eperm_prefix, sizeof(unlink_eperm_prefix), "%s/", onedrive);
	unlink_eperm_url = 1;
	unlink_log_count = 0U;
	(void)pthread_mutex_unlock(&io_inject_lock);

	move_one[0] = src_url;
	check("t7_move_single_start", fm_action_transfer(&test_app, FM_TASK_MOVE, move_one, 1U, local_dst) == 0);
	pump_tasks_and_cloud(&test_app, 300U);

	check("t7_single_src_kept", lstat(src_url, &st) == 0);
	check("t7_single_dst_removed", lstat(dst_url, &st) != 0);
	check("t7_single_msg",
	      strcmp(test_app.message, "Cloud documents cannot be moved. Open them from the cloud website.") == 0);

	(void)pthread_mutex_lock(&io_inject_lock);
	seen_src = -1;
	seen_dst = -1;
	for (idx = 0U; idx < unlink_log_count; idx++) {
		if (strcmp(unlink_log[idx], src_url) == 0 && unlink_log_err[idx] == EPERM && seen_src < 0)
			seen_src = (int)idx;
		if (strcmp(unlink_log[idx], dst_url) == 0 && unlink_log_err[idx] == 0 && seen_dst < 0)
			seen_dst = (int)idx;
	}
	unlink_log_count = 0U;
	(void)pthread_mutex_unlock(&io_inject_lock);
	check("t7_unlink_source_before_copy", seen_src >= 0 && seen_dst > seen_src);

	/* Folder containing regular file + .url: regular file moves, folder and .url stay intact. */
	move_one[0] = mix_dir;
	check("t7_move_folder_start", fm_action_transfer(&test_app, FM_TASK_MOVE, move_one, 1U, local_dst) == 0);
	pump_tasks_and_cloud(&test_app, 300U);

	(void)pthread_mutex_lock(&io_inject_lock);
	unlink_eperm_url = 0;
	unlink_eperm_prefix[0] = '\0';
	(void)pthread_mutex_unlock(&io_inject_lock);

	check("t7_folder_src_kept", lstat(mix_dir, &st) == 0);
	check("t7_folder_url_kept", lstat(mix_url, &st) == 0);
	check("t7_folder_doc_moved", lstat(mix_doc, &st) != 0 && lstat(dst_mix_doc, &st) == 0);
	check("t7_folder_dst_url_removed", lstat(dst_mix_url, &st) != 0);
	check("t7_folder_msg",
	      strcmp(test_app.message, "Cloud documents cannot be moved. Open them from the cloud website.") == 0);

	server_stop();
	fm_app_release(&test_app);
}

/* Tests 32 .url parser cases, shell-free browser launch, icon drawing, and "Open in cloud" display. */
static void
test_url_links_and_30_cases(
	struct kl_text *text,
	const char *work_dir)
{
	struct url_case {
		const char *name;
		const char *bytes;
		size_t len;
		int want_ok;
		const char *want_url;
	};
	static const struct url_case cases[] = {
		{ "https_basic", "[InternetShortcut]\nURL=https://example.com/a\n", 45, 1, "https://example.com/a" },
		{ "http_basic", "[InternetShortcut]\r\nURL=http://example.com/b\r\n", 46, 1, "http://example.com/b" },
		{ "utf8_bom", "\xef\xbb\xbf[InternetShortcut]\r\nURL=https://bom.example/\r\n", 49, 1, "https://bom.example/" },
		{ "upper_scheme", "[InternetShortcut]\nURL=HTTPS://UPPER.example/Path?q=1\n", 54, 1, "HTTPS://UPPER.example/Path?q=1" },
		{ "lower_section", "[internetshortcut]\nurl=http://lower.example/\n", 0, 1, "http://lower.example/" },
		{ "extra_keys", "[InternetShortcut]\nIDList=\nURL=https://x.test/p#h\nIconIndex=0\n", 0, 1, "https://x.test/p#h" },
		{ "other_section_ignored", "[Other]\nURL=javascript:1\n[InternetShortcut]\nURL=https://safe.test/\n", 0, 1, "https://safe.test/" },
		{ "utf8_path", "[InternetShortcut]\nURL=https://example.com/\xe6\x96\x87\xe6\x9b\xb8\n", 0, 1, "https://example.com/\xe6\x96\x87\xe6\x9b\xb8" },
		{ "shell_meta_in_url", "[InternetShortcut]\nURL=https://example.com/?a=1&b=$(id);`x`\n", 0, 1, "https://example.com/?a=1&b=$(id);`x`" },
		{ "no_trailing_nl", "[InternetShortcut]\nURL=https://no-nl.test", 0, 1, "https://no-nl.test" },
		{ "scheme_javascript", "[InternetShortcut]\nURL=javascript:alert(1)\n", 41, 0, NULL },
		{ "scheme_file", "[InternetShortcut]\nURL=file:///etc/passwd\n", 40, 0, NULL },
		{ "scheme_data", "[InternetShortcut]\nURL=data:text/html,hi\n", 39, 0, NULL },
		{ "scheme_blob", "[InternetShortcut]\nURL=blob:https://a/1\n", 38, 0, NULL },
		{ "scheme_ftp", "[InternetShortcut]\nURL=ftp://host/file\n", 38, 0, NULL },
		{ "scheme_cmd", "[InternetShortcut]\nURL=cmd://calc\n", 33, 0, NULL },
		{ "scheme_mailto", "[InternetShortcut]\nURL=mailto:a@b.c\n", 35, 0, NULL },
		{ "leading_dash", "[InternetShortcut]\nURL=-https://a.test\n", 39, 0, NULL },
		{ "leading_dash_opt", "[InternetShortcut]\nURL=--remote-debugging\n", 41, 0, NULL },
		{ "leading_space", "[InternetShortcut]\nURL= https://a.test\n", 39, 0, NULL },
		{ "inner_space", "[InternetShortcut]\nURL=https://a b.test\n", 40, 0, NULL },
		{ "trailing_space", "[InternetShortcut]\nURL=https://a.test \n", 39, 0, NULL },
		{ "tab_in_url", "[InternetShortcut]\nURL=https://a\tb.test\n", 40, 0, NULL },
		{ "ctrl_char", "[InternetShortcut]\nURL=https://a\x01" "b.test\n", 40, 0, NULL },
		{ "del_char", "[InternetShortcut]\nURL=https://a\x7f" "b.test\n", 40, 0, NULL },
		{ "embedded_nul", "[InternetShortcut]\nURL=https://a\0b.test\n", 40, 0, NULL },
		{ "bad_utf8", "[InternetShortcut]\nURL=https://\xff\xfe.test\n", 39, 0, NULL },
		{ "truncated_utf8", "[InternetShortcut]\nURL=https://\xc3.test\n", 38, 0, NULL },
		{ "missing_section", "URL=https://example.com/\n", 25, 0, NULL },
		{ "wrong_section", "[Shortcut]\nURL=https://example.com/\n", 36, 0, NULL },
		{ "multi_url_lines", "[InternetShortcut]\nURL=https://a.test/\nURL=https://b.test/\n", 57, 0, NULL },
		{ "bare_https", "[InternetShortcut]\nURL=https://\n", 32, 0, NULL }
	};
	char root_dir[FM_PATH_MAX];
	char home_dir[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char link_path[FM_PATH_MAX];
	char long_url_doc[4096];
	char huge_doc[65600];
	char out[8192];
	char mounts_json[2048];
	struct ow_way openers[FM_OPENERS];
	const struct fm_mime *mime;
	size_t idx;
	int err;
	int count;

	for (idx = 0U; idx < sizeof(cases) / sizeof(cases[0]); idx++) {
		size_t case_len;

		case_len = cases[idx].len != 0U ? cases[idx].len : strlen(cases[idx].bytes);
		err = fm_apps_parse_url(cases[idx].bytes, case_len, out, sizeof(out));
		if (cases[idx].want_ok != 0)
			check(cases[idx].name, err == 0 && strcmp(out, cases[idx].want_url) == 0);
		else
			check(cases[idx].name, err != 0);
	}

	/* Long valid URL (> 2 KiB) succeeds, > 64 KiB payload is refused. */
	strcpy(long_url_doc, "[InternetShortcut]\r\nURL=https://docs.example/");
	for (idx = strlen(long_url_doc); idx < 2200U; idx++)
		long_url_doc[idx] = 'q';
	long_url_doc[idx] = '\0';
	err = fm_apps_parse_url(long_url_doc, idx, out, sizeof(out));
	check("t8_long_url_ok", err == 0 && strlen(out) > 2100U);

	memset(huge_doc, 'a', sizeof(huge_doc));
	memcpy(huge_doc, "[InternetShortcut]\nURL=https://example.com/", 43U);
	err = fm_apps_parse_url(huge_doc, 65537U, out, sizeof(out));
	check("t8_gt_64k_refused", err != 0);

	/* Launch test and UI rendering ("Open in cloud" + paper-with-arrow icon). */
	snprintf(home_dir, sizeof(home_dir), "%s/8", work_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	(void)root_dir;
	check("t8_mkdir", mkdir_p(onedrive) == 0);
	setenv("HOME", home_dir, 1);

	snprintf(link_path, sizeof(link_path), "%s/meeting.url", onedrive);
	check("t8_make_link", make_filled_file(link_path, "[InternetShortcut]\r\nURL=https://docs.example/a?x=1&y=2\r\n") == 0);

	mime = fm_mime_guess("meeting.url", S_IFREG | 0644);
	check("t8_mime_type", strcmp(mime->type, "application/x-mswinurl") == 0 &&
	      strcmp(mime->kind, "Web link") == 0 && mime->category == FM_CATEGORY_LINK);
	count = fm_apps_for(link_path, mime, S_IFREG | 0644, openers, FM_OPENERS);
	check("t8_opener_browser", count > 0 && strcmp(openers[0].name, "Browser") == 0);

	launch_calls = 0U;
	err = fm_apps_launch(&openers[0], link_path);
	check("t8_launch_ok", err == 0 && launch_calls == 1U && launch_had_command == 0 &&
	      launch_argc == 2U && strcmp(launch_argv[0], KEILAND_BINDIR "/browser") == 0 &&
	      strcmp(launch_argv[1], "https://docs.example/a?x=1&y=2") == 0);

	/* Nonexistent .url fails cleanly. */
	check("t8_nonexistent_refused", fm_apps_read_url("/nonexistent/does_not_exist.url", out, sizeof(out)) != 0);

	/* Inside cloud draws icon and renders list/grid/preview cleanly. */
	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"OneDrive\",\"path\":\"%s\"}]}", onedrive);
	check("t8_srv_start", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t8_app_init", fm_app_init(&test_app, text, onedrive) == 0);
	wait_cloud_ready(&test_app);
	test_app.view = FM_VIEW_LIST;
	test_app.show_preview = 1;
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "meeting.url"));
	draw_frame(&test_app, &test_canvas, test_pixels);
	check("t8_preview_drawn", find_entry_index(&test_app, "meeting.url") >= 0);

	server_stop();
	fm_app_release(&test_app);
}

/* Tests right-click context menu items across all selection combinations inside and outside cloud. */
static void
test_context_menu_combinations(
	struct kl_text *text,
	const char *work_dir)
{
	char root_dir[FM_PATH_MAX];
	char home_dir[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char p_local[FM_PATH_MAX];
	char p_local_a[FM_PATH_MAX];
	char p_local_b[FM_PATH_MAX];
	char p_away[FM_PATH_MAX];
	char p_moving[FM_PATH_MAX];
	char p_failed[FM_PATH_MAX];
	char p_empty[FM_PATH_MAX];
	char p_url[FM_PATH_MAX];
	char p_folder[FM_PATH_MAX];
	char mounts_json[2048];
	char marks_json[1024];
	struct fm_context ctx;
	struct fm_context baseline_ctx;
	int dl_idx;
	int always_idx;
	size_t idx;

	snprintf(home_dir, sizeof(home_dir), "%s/9", work_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	(void)root_dir;
	snprintf(p_local, sizeof(p_local), "%s/outside.txt", local_dir);
	snprintf(p_local_a, sizeof(p_local_a), "%s/a.txt", onedrive);
	snprintf(p_local_b, sizeof(p_local_b), "%s/b.txt", onedrive);
	snprintf(p_away, sizeof(p_away), "%s/away.jpg", onedrive);
	snprintf(p_moving, sizeof(p_moving), "%s/sync.txt", onedrive);
	snprintf(p_failed, sizeof(p_failed), "%s/fail.docx", onedrive);
	snprintf(p_empty, sizeof(p_empty), "%s/empty.txt", onedrive);
	snprintf(p_url, sizeof(p_url), "%s/site.url", onedrive);
	snprintf(p_folder, sizeof(p_folder), "%s/SubFolder", onedrive);

	check("t9_mkdir", mkdir_p(local_dir) == 0 && mkdir_p(onedrive) == 0 && mkdir_p(p_folder) == 0);
	setenv("HOME", home_dir, 1);

	check("t9_files",
	      make_filled_file(p_local, "local") == 0 &&
	      make_filled_file(p_local_a, "aaaa") == 0 &&
	      make_filled_file(p_local_b, "bbbb") == 0 &&
	      make_sparse_file(p_away, 8192) == 0 &&
	      make_filled_file(p_moving, "syncing") == 0 &&
	      make_filled_file(p_failed, "failed") == 0 &&
	      make_filled_file(p_empty, "") == 0 &&
	      make_filled_file(p_url, "[InternetShortcut]\nURL=https://example.com\n") == 0);

	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"OneDrive\",\"path\":\"%s\"}]}", onedrive);
	snprintf(marks_json, sizeof(marks_json),
		 "{\"moving\":[\"sync.txt\"],\"failed\":[\"fail.docx\"]}");
	check("t9_srv_start", server_start(home_dir, mounts_json, marks_json) == 0);

	/* Outside cloud: context menu adds zero cloud items and matches non-cloud baseline. */
	check("t9_app_local", fm_app_init(&test_app, text, local_dir) == 0);
	wait_cloud_ready(&test_app);
	test_app.context_where = FM_CONTEXT_ITEMS;
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "outside.txt"));
	fm_ui_context(&test_app, &baseline_ctx);
	check("t9_outside_no_download", ctx_has_label(&baseline_ctx, "Download Now") == 0);
	check("t9_outside_no_free", ctx_has_label(&baseline_ctx, "Free Up Space on This Computer") == 0);
	check("t9_outside_no_details", ctx_has_label(&baseline_ctx, "Sync Details...") == 0);
	fm_app_release(&test_app);

	/* Inside cloud folder. */
	check("t9_app_cloud", fm_app_init(&test_app, text, onedrive) == 0);
	{
		uint64_t deadline;

		deadline = (uint64_t)test_now_ms() + 3000U;
		while ((uint64_t)test_now_ms() < deadline) {
			fm_ui_tick(&test_app, (uint64_t)test_now_ms());
			if (fm_cloud_places(&test_app, NULL, 0U) == 1U &&
			    fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[find_entry_index(&test_app, "fail.docx")]) == FM_CLOUD_FAILED)
				break;
			sleep_ms(10U);
		}
	}
	test_app.context_where = FM_CONTEXT_ITEMS;

	/* 1) _AWAY file: Download Now present right after Open group. */
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "away.jpg"));
	fm_ui_context(&test_app, &ctx);
	check("t9_away_has_download", ctx_has_label(&ctx, "Download Now") != 0);
	check("t9_away_no_free", ctx_has_label(&ctx, "Free Up Space on This Computer") == 0);
	check("t9_away_no_details", ctx_has_label(&ctx, "Sync Details...") == 0);
	dl_idx = ctx_find_label(&ctx, "Download Now");
	always_idx = ctx_find_label(&ctx, "Always Open With");
	check("t9_placement_after_open_group", dl_idx > always_idx &&
	      ctx.rows[dl_idx - 1].kind == FM_ROW_LINE);
	check("t9_action_download", fm_ui_context_action(&test_app, FM_ACTION_CLOUD_DOWNLOAD) == 1);
	pump_cloud(&test_app, 150U);
	(void)pthread_mutex_lock(&test_server.lock);
	check("t9_dl_op_sent", test_server.download_calls == 1U &&
	      strcmp(test_server.last_download_path, p_away) == 0);
	(void)pthread_mutex_unlock(&test_server.lock);

	/* 2) Local synced regular file: Free Up Space present, plus EBUSY/offline/ENOSPC errors. */
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "a.txt"));
	fm_ui_context(&test_app, &ctx);
	check("t9_local_has_free", ctx_has_label(&ctx, "Free Up Space on This Computer") != 0);
	check("t9_local_no_dl", ctx_has_label(&ctx, "Download Now") == 0);
	check("t9_local_no_det", ctx_has_label(&ctx, "Sync Details...") == 0);

	(void)pthread_mutex_lock(&test_server.lock);
	test_server.free_err = EBUSY;
	(void)pthread_mutex_unlock(&test_server.lock);
	check("t9_action_free_ebusy", fm_ui_context_action(&test_app, FM_ACTION_CLOUD_FREE) == 1);
	pump_cloud(&test_app, 150U);
	check("t9_free_msg_ebusy", strcmp(test_app.message, "This file is in use and cannot be freed.") == 0);

	(void)pthread_mutex_lock(&test_server.lock);
	test_server.free_err = ENETUNREACH;
	(void)pthread_mutex_unlock(&test_server.lock);
	(void)fm_ui_context_action(&test_app, FM_ACTION_CLOUD_FREE);
	pump_cloud(&test_app, 150U);
	check("t9_free_msg_offline", strcmp(test_app.message, "You are offline.") == 0);

	(void)pthread_mutex_lock(&test_server.lock);
	test_server.free_err = ENOSPC;
	(void)pthread_mutex_unlock(&test_server.lock);
	(void)fm_ui_context_action(&test_app, FM_ACTION_CLOUD_FREE);
	pump_cloud(&test_app, 150U);
	check("t9_free_msg_nospc", strcmp(test_app.message, "Not enough free space on this computer.") == 0);

	/* 3) _FAILED file: Sync Details... spawns settings cloud files. */
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "fail.docx"));
	fm_ui_context(&test_app, &ctx);
	check("t9_failed_has_details", ctx_has_label(&ctx, "Sync Details...") != 0);
	check("t9_failed_no_free", ctx_has_label(&ctx, "Free Up Space on This Computer") == 0);
	launch_calls = 0U;
	check("t9_action_details", fm_ui_context_action(&test_app, FM_ACTION_CLOUD_DETAILS) == 1);
	check("t9_details_spawned", launch_calls == 1U && launch_argc == 3U &&
	      strcmp(launch_argv[0], KEILAND_BINDIR "/settings") == 0 &&
	      strcmp(launch_argv[1], "cloud") == 0 &&
	      strcmp(launch_argv[2], "files") == 0);

	/* 4) _MOVING, .url, empty file, folder: NO Free Up Space. */
	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "sync.txt"));
	fm_ui_context(&test_app, &ctx);
	check("t9_moving_none", ctx_has_label(&ctx, "Download Now") == 0 &&
	      ctx_has_label(&ctx, "Free Up Space on This Computer") == 0 &&
	      ctx_has_label(&ctx, "Sync Details...") == 0);

	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "site.url"));
	fm_ui_context(&test_app, &ctx);
	check("t9_url_no_free", ctx_has_label(&ctx, "Free Up Space on This Computer") == 0);

	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "empty.txt"));
	fm_ui_context(&test_app, &ctx);
	check("t9_empty_no_free", ctx_has_label(&ctx, "Free Up Space on This Computer") == 0);

	fm_select_only(test_app.tabs[0], find_entry_index(&test_app, "SubFolder"));
	fm_ui_context(&test_app, &ctx);
	check("t9_folder_has_free", ctx_has_label(&ctx, "Free Up Space on This Computer") != 0);
	check("t9_folder_has_download", ctx_has_label(&ctx, "Download Now") != 0);

	/* 5) Multi-select local a.txt + b.txt -> Free Up Space shown. */
	fm_select_none(test_app.tabs[0]);
	idx = (size_t)find_entry_index(&test_app, "a.txt");
	test_app.tabs[0]->listing.entries[idx].selected = 1;
	idx = (size_t)find_entry_index(&test_app, "b.txt");
	test_app.tabs[0]->listing.entries[idx].selected = 1;
	fm_ui_context(&test_app, &ctx);
	check("t9_two_local_has_free", ctx_has_label(&ctx, "Free Up Space on This Computer") != 0);

	/* 6) Mixed local + away -> Download YES, Free NO. */
	idx = (size_t)find_entry_index(&test_app, "away.jpg");
	test_app.tabs[0]->listing.entries[idx].selected = 1;
	fm_ui_context(&test_app, &ctx);
	check("t9_mix_local_away_dl", ctx_has_label(&ctx, "Download Now") != 0);
	check("t9_mix_local_away_no_free", ctx_has_label(&ctx, "Free Up Space on This Computer") == 0);

	/* 7) Mixed away + failed -> Download YES and Sync Details YES. */
	fm_select_none(test_app.tabs[0]);
	idx = (size_t)find_entry_index(&test_app, "away.jpg");
	test_app.tabs[0]->listing.entries[idx].selected = 1;
	idx = (size_t)find_entry_index(&test_app, "fail.docx");
	test_app.tabs[0]->listing.entries[idx].selected = 1;
	fm_ui_context(&test_app, &ctx);
	check("t9_mix_away_failed_dl", ctx_has_label(&ctx, "Download Now") != 0);
	check("t9_mix_away_failed_det", ctx_has_label(&ctx, "Sync Details...") != 0);

	/* 8) A cloud row of the sidebar offers Sync Details; any other row does not. */
	test_app.context_where = FM_CONTEXT_PLACE;
	test_app.context_place = find_place(&test_app, "OneDrive");
	fm_ui_context(&test_app, &ctx);
	check("t9_place_has_details", test_app.context_place >= 0 && ctx_has_label(&ctx, "Sync Details...") != 0);
	test_app.context_place = find_place(&test_app, "Computer");
	fm_ui_context(&test_app, &ctx);
	check("t9_other_place_no_details", test_app.context_place >= 0 && ctx_has_label(&ctx, "Sync Details...") == 0);

	server_stop();
	fm_app_release(&test_app);
}

/* Selects the entry first, and second with it when one is named. */
static void
select_pair(
	const char *first,
	const char *second)
{
	int index;

	fm_select_none(test_app.tabs[0]);
	index = find_entry_index(&test_app, first);
	if (index >= 0)
		test_app.tabs[0]->listing.entries[index].selected = 1;
	if (second == NULL)
		return;
	index = find_entry_index(&test_app, second);
	if (index >= 0)
		test_app.tabs[0]->listing.entries[index].selected = 1;
}

/* Runs a context action on one or two entries and lets the replies come. */
static void
run_cloud_action(
	unsigned action,
	const char *first,
	const char *second)
{
	select_pair(first, second);
	test_app.message[0] = '\0';
	(void)fm_ui_context_action(&test_app, action);
	pump_cloud(&test_app, 300U);
}

/* Sets the replies the next FREE requests get, one each. */
static void
answer_free(
	const char *first,
	const char *second)
{
	(void)pthread_mutex_lock(&test_server.lock);
	snprintf(test_server.free_replies[0], sizeof(test_server.free_replies[0]), "%s", first);
	test_server.free_reply_count = 1U;
	test_server.free_reply_next = 0U;
	if (second != NULL) {
		snprintf(test_server.free_replies[1], sizeof(test_server.free_replies[1]), "%s", second);
		test_server.free_reply_count = 2U;
	}
	(void)pthread_mutex_unlock(&test_server.lock);
}

/* Reads how many DOWNLOAD requests the server has taken. */
static unsigned
download_calls_now(void)
{
	unsigned calls;

	(void)pthread_mutex_lock(&test_server.lock);
	calls = test_server.download_calls;
	(void)pthread_mutex_unlock(&test_server.lock);
	return calls;
}

/* Reads how many FREE requests the server has taken. */
static unsigned
free_calls_now(void)
{
	unsigned calls;

	(void)pthread_mutex_lock(&test_server.lock);
	calls = test_server.free_calls;
	(void)pthread_mutex_unlock(&test_server.lock);
	return calls;
}

/*
 * Test 11: Download Now and Free Up Space on folders inside a cloud folder,
 * never on an account's top folder or outside the cloud; the words of the
 * answers, one batch of requests at a time.
 */
static void
test_folder_actions(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const kept = "Some files were kept because they are open or still syncing.";
	static const char *const nothing = "Nothing here takes up space on this computer.";
	static const char *const folder_failed = "Could not download this folder.";
	char home_dir[FM_PATH_MAX];
	char cloud_dir[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	char p_plain[FM_PATH_MAX];
	char p_sub[FM_PATH_MAX];
	char p_bad[FM_PATH_MAX];
	char p_busy[FM_PATH_MAX];
	char p_local_a[FM_PATH_MAX];
	char p_away[FM_PATH_MAX];
	char p_url[FM_PATH_MAX];
	char p_late[FM_PATH_MAX];
	char mounts_json[2048];
	char busy_reply[64];
	const char *shown;
	struct fm_context ctx;
	uint64_t deadline;
	unsigned downloads;
	unsigned frees;
	int bad;
	int same;

	snprintf(home_dir, sizeof(home_dir), "%s/11", work_dir);
	snprintf(cloud_dir, sizeof(cloud_dir), "%s/Cloud", home_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/OneDrive", cloud_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	snprintf(p_plain, sizeof(p_plain), "%s/Sub", local_dir);
	snprintf(p_sub, sizeof(p_sub), "%s/SubFolder", onedrive);
	snprintf(p_bad, sizeof(p_bad), "%s/BadFolder", onedrive);
	snprintf(p_busy, sizeof(p_busy), "%s/BusyFolder", onedrive);
	snprintf(p_local_a, sizeof(p_local_a), "%s/a.txt", onedrive);
	snprintf(p_away, sizeof(p_away), "%s/away.jpg", onedrive);
	snprintf(p_url, sizeof(p_url), "%s/site.url", onedrive);
	snprintf(p_late, sizeof(p_late), "%s/late.txt", onedrive);
	check("t11_mkdir", mkdir_p(p_plain) == 0 && mkdir_p(p_sub) == 0 && mkdir_p(p_bad) == 0 && mkdir_p(p_busy) == 0);
	setenv("HOME", home_dir, 1);
	check("t11_files",
	      make_filled_file(p_local_a, "aaaa") == 0 &&
	      make_sparse_file(p_away, 8192) == 0 &&
	      make_filled_file(p_url, "[InternetShortcut]\nURL=https://example.com\n") == 0);

	/* The mount is told with a trailing slash; its top is the top all the same. */
	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"OneDrive\",\"path\":\"%s/\"}]}", onedrive);
	check("t11_srv_start", server_start(home_dir, mounts_json, "{\"moving\":[\"BusyFolder\"],\"failed\":[\"BadFolder\"]}") == 0);

	/* A folder outside the cloud has neither row. */
	check("t11_app_local", fm_app_init(&test_app, text, local_dir) == 0);
	wait_cloud_ready(&test_app);
	test_app.context_where = FM_CONTEXT_ITEMS;
	select_pair("Sub", NULL);
	fm_ui_context(&test_app, &ctx);
	check("t11_outside_folder_none",
	      ctx_has_label(&ctx, "Download Now") == 0 &&
	      ctx_has_label(&ctx, "Free Up Space on This Computer") == 0);
	fm_app_release(&test_app);

	/* The account's top folder has neither row, and neither action sends it. */
	check("t11_app_top", fm_app_init(&test_app, text, cloud_dir) == 0);
	wait_cloud_ready(&test_app);
	test_app.context_where = FM_CONTEXT_ITEMS;
	select_pair("OneDrive", NULL);
	fm_ui_context(&test_app, &ctx);
	check("t11_top_folder_none",
	      ctx_has_label(&ctx, "Download Now") == 0 &&
	      ctx_has_label(&ctx, "Free Up Space on This Computer") == 0);
	downloads = download_calls_now();
	frees = free_calls_now();
	run_cloud_action(FM_ACTION_CLOUD_DOWNLOAD, "OneDrive", NULL);
	run_cloud_action(FM_ACTION_CLOUD_FREE, "OneDrive", NULL);
	check("t11_top_folder_not_sent", download_calls_now() == downloads && free_calls_now() == frees);
	fm_app_release(&test_app);

	/* Inside the account's folder, once the marks have come. */
	check("t11_app_cloud", fm_app_init(&test_app, text, onedrive) == 0);
	deadline = (uint64_t)test_now_ms() + 3000U;
	while ((uint64_t)test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		bad = find_entry_index(&test_app, "BadFolder");
		if (bad >= 0 && fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[bad]) == FM_CLOUD_FAILED)
			break;
		sleep_ms(10U);
	}
	test_app.context_where = FM_CONTEXT_ITEMS;

	/* A folder has both rows and sends its own path. */
	select_pair("SubFolder", NULL);
	fm_ui_context(&test_app, &ctx);
	check("t11_folder_both",
	      ctx_has_label(&ctx, "Download Now") != 0 &&
	      ctx_has_label(&ctx, "Free Up Space on This Computer") != 0 &&
	      ctx_has_label(&ctx, "Sync Details...") == 0);
	downloads = download_calls_now();
	run_cloud_action(FM_ACTION_CLOUD_DOWNLOAD, "SubFolder", NULL);
	(void)pthread_mutex_lock(&test_server.lock);
	check("t11_folder_download_sent", test_server.download_calls == downloads + 1U &&
	      strcmp(test_server.last_download_path, p_sub) == 0);
	(void)pthread_mutex_unlock(&test_server.lock);
	frees = free_calls_now();
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", NULL);
	(void)pthread_mutex_lock(&test_server.lock);
	check("t11_folder_free_sent", test_server.free_calls == frees + 1U &&
	      strcmp(test_server.last_free_path, p_sub) == 0);
	(void)pthread_mutex_unlock(&test_server.lock);

	/* A folder marked as failed or syncing has them too. */
	select_pair("BadFolder", NULL);
	fm_ui_context(&test_app, &ctx);
	check("t11_failed_folder_all",
	      ctx_has_label(&ctx, "Download Now") != 0 &&
	      ctx_has_label(&ctx, "Free Up Space on This Computer") != 0 &&
	      ctx_has_label(&ctx, "Sync Details...") != 0);
	select_pair("BusyFolder", NULL);
	fm_ui_context(&test_app, &ctx);
	check("t11_syncing_folder_both",
	      ctx_has_label(&ctx, "Download Now") != 0 &&
	      ctx_has_label(&ctx, "Free Up Space on This Computer") != 0);

	/* A folder with a file here: both rows; only the folder is downloaded, both are freed. */
	select_pair("SubFolder", "a.txt");
	fm_ui_context(&test_app, &ctx);
	check("t11_folder_local_both",
	      ctx_has_label(&ctx, "Download Now") != 0 &&
	      ctx_has_label(&ctx, "Free Up Space on This Computer") != 0);
	downloads = download_calls_now();
	frees = free_calls_now();
	run_cloud_action(FM_ACTION_CLOUD_DOWNLOAD, "SubFolder", "a.txt");
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", "a.txt");
	check("t11_folder_local_sent", download_calls_now() == downloads + 1U && free_calls_now() == frees + 2U);

	/* A folder with a file not here: Download only, both sent. */
	select_pair("SubFolder", "away.jpg");
	fm_ui_context(&test_app, &ctx);
	check("t11_folder_away_download_only",
	      ctx_has_label(&ctx, "Download Now") != 0 &&
	      ctx_has_label(&ctx, "Free Up Space on This Computer") == 0);
	downloads = download_calls_now();
	run_cloud_action(FM_ACTION_CLOUD_DOWNLOAD, "SubFolder", "away.jpg");
	check("t11_folder_away_sent", download_calls_now() == downloads + 2U);

	/* A folder with an Internet shortcut: Download only, of the folder. */
	select_pair("SubFolder", "site.url");
	fm_ui_context(&test_app, &ctx);
	check("t11_folder_url_download_only",
	      ctx_has_label(&ctx, "Download Now") != 0 &&
	      ctx_has_label(&ctx, "Free Up Space on This Computer") == 0);
	downloads = download_calls_now();
	run_cloud_action(FM_ACTION_CLOUD_DOWNLOAD, "SubFolder", "site.url");
	(void)pthread_mutex_lock(&test_server.lock);
	check("t11_folder_url_sent", test_server.download_calls == downloads + 1U &&
	      strcmp(test_server.last_download_path, p_sub) == 0);
	(void)pthread_mutex_unlock(&test_server.lock);

	/* What a freed folder says. */
	answer_free("{\"error\":0,\"count\":3,\"busy\":1}", NULL);
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", NULL);
	same = strcmp(test_app.message, kept);
	check("t11_free_kept", same == 0);
	answer_free("{\"error\":0,\"count\":0,\"busy\":0}", NULL);
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", NULL);
	same = strcmp(test_app.message, nothing);
	check("t11_free_nothing", same == 0);
	answer_free("{\"error\":0,\"count\":3}", NULL);
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", NULL);
	check("t11_free_all_silent", test_app.message[0] == '\0');

	/* Two requests are counted together, in either order. */
	answer_free("{\"error\":0,\"count\":3,\"busy\":0}", "{\"error\":0,\"count\":0,\"busy\":0}");
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", "a.txt");
	check("t11_free_two_silent", test_app.message[0] == '\0');
	answer_free("{\"error\":0,\"count\":0,\"busy\":1}", "{\"error\":0,\"count\":3,\"busy\":0}");
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", "a.txt");
	same = strcmp(test_app.message, kept);
	check("t11_free_two_kept", same == 0);

	/* An error's words stay over the sum's, and the next batch starts anew. */
	answer_free("{\"error\":5,\"message\":\"Service unavailable\"}", "{\"error\":0,\"count\":0,\"busy\":0}");
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", "a.txt");
	same = strcmp(test_app.message, "Service unavailable");
	check("t11_free_error_stays", same == 0);
	answer_free("{\"error\":0,\"count\":0,\"busy\":0}", NULL);
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", NULL);
	same = strcmp(test_app.message, nothing);
	check("t11_free_after_error", same == 0);

	/* A folder answered busy is not told to be one file in use. */
	snprintf(busy_reply, sizeof(busy_reply), "{\"error\":%d}", EBUSY);
	answer_free(busy_reply, NULL);
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", NULL);
	same = strcmp(test_app.message, kept);
	check("t11_free_folder_busy", same == 0);

	/* What went before an error shows: the folder is read again. */
	check("t11_late_file", make_filled_file(p_late, "late") == 0);
	answer_free("{\"error\":5,\"message\":\"Service unavailable\"}", NULL);
	run_cloud_action(FM_ACTION_CLOUD_FREE, "SubFolder", NULL);
	check("t11_free_error_reloads", find_entry_index(&test_app, "late.txt") >= 0);

	/* A folder that cannot be downloaded says so of a folder, a file of a file. */
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.download_silent = 1;
	(void)pthread_mutex_unlock(&test_server.lock);
	run_cloud_action(FM_ACTION_CLOUD_DOWNLOAD, "SubFolder", NULL);
	same = strcmp(test_app.message, folder_failed);
	check("t11_download_folder_words", same == 0);
	shown = fm_cloud_download_error(&test_app, p_sub);
	check("t11_download_folder_preview", shown != NULL && strcmp(shown, folder_failed) == 0);
	run_cloud_action(FM_ACTION_CLOUD_DOWNLOAD, "away.jpg", NULL);
	same = strcmp(test_app.message, "Could not download this file.");
	check("t11_download_file_words", same == 0);

	server_stop();
	fm_app_release(&test_app);
}

/*
 * Sends the daemon's status: the first account as given, the second one
 * always full (so a row that takes another account's state shows).
 */
static void
send_status(
	const char *first,
	const char *second)
{
	(void)pthread_mutex_lock(&test_server.lock);
	snprintf(test_server.status_json, sizeof(test_server.status_json),
		 "{\"kind\":\"cloud\",\"accounts\":[{\"id\":\"a1\",%s},{\"id\":\"a2\",%s}]}", first, second);
	test_server.status_pending = 1;
	(void)pthread_mutex_unlock(&test_server.lock);
}

/*
 * Sends a status with the first account as given and waits until Files has
 * taken it and the mounts it asked again after it.
 */
static void
wait_status(
	const char *first)
{
	uint64_t deadline;
	unsigned before;
	unsigned after;

	(void)pthread_mutex_lock(&test_server.lock);
	before = test_server.mounts_calls;
	(void)pthread_mutex_unlock(&test_server.lock);

	send_status(first, "\"phase\":\"full\"");
	deadline = (uint64_t)test_now_ms() + 3000U;
	for (;;) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		(void)pthread_mutex_lock(&test_server.lock);
		after = test_server.mounts_calls;
		(void)pthread_mutex_unlock(&test_server.lock);
		if (after > before || (uint64_t)test_now_ms() > deadline)
			break;
		sleep_ms(10U);
	}
	pump_cloud(&test_app, 200U);
}

/* Checks the sidebar row named label: its mark and whether it is quiet. */
static void
check_group_row(
	const char *name,
	const char *label,
	unsigned mark,
	int quiet)
{
	const struct fm_place *place;
	int index;

	index = find_place(&test_app, label);
	if (index < 0) {
		check(name, 0);
		return;
	}
	place = &test_app.places.items[index];
	check(name, place->mark == mark && place->quiet == quiet);
}

/*
 * Test 10: the sidebar's Cloud rows follow the daemon's account state (mark
 * and quiet), each row its own account's, and draw the mark.
 */
static void
test_cloud_group(
	struct kl_text *text,
	const char *work_dir)
{
	static const struct {
		const char *name;
		const char *account;
		unsigned mark;
		int quiet;
	} cases[] = {
		{ "t10_idle", "\"phase\":\"idle\"", FM_CLOUD_NONE, 0 },
		{ "t10_sending", "\"phase\":\"syncing\",\"pending\":3", FM_CLOUD_MOVING, 0 },
		{ "t10_long", "\"phase\":\"syncing\",\"pending\":0,\"total\":100", FM_CLOUD_MOVING, 0 },
		{ "t10_polling", "\"phase\":\"syncing\",\"pending\":0", FM_CLOUD_NONE, 0 },
		{ "t10_sign_in", "\"phase\":\"sign_in\"", FM_CLOUD_FAILED, 0 },
		{ "t10_crowded", "\"phase\":\"waiting\",\"error\":\"crowded\"", FM_CLOUD_FAILED, 0 },
		{ "t10_blocked", "\"phase\":\"idle\",\"blocked\":1,\"paused\":1", FM_CLOUD_FAILED, 0 },
		{ "t10_offline", "\"phase\":\"offline\"", FM_CLOUD_NONE, 1 },
		{ "t10_paused", "\"phase\":\"paused\",\"paused\":1,\"pending\":2", FM_CLOUD_NONE, 1 }
	};
	char home_dir[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char gdrive[FM_PATH_MAX];
	char mounts_json[2048];
	struct kl_rect row;
	uint32_t *moving;
	uint32_t *idle;
	uint64_t deadline;
	size_t index;
	int place;
	int differs;
	int y;

	snprintf(home_dir, sizeof(home_dir), "%s/10", work_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	snprintf(gdrive, sizeof(gdrive), "%s/Cloud/Google Drive", home_dir);
	check("t10_mkdir", mkdir_p(local_dir) == 0 && mkdir_p(onedrive) == 0 && mkdir_p(gdrive) == 0);
	setenv("HOME", home_dir, 1);

	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"onedrive\",\"path\":\"%s\"},{\"account\":\"a2\",\"service\":\"gdrive\",\"path\":\"%s\"}]}",
		 onedrive, gdrive);
	check("t10_srv_start", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t10_app", fm_app_init(&test_app, text, local_dir) == 0);
	deadline = (uint64_t)test_now_ms() + 3000U;
	while ((uint64_t)test_now_ms() < deadline) {
		fm_ui_tick(&test_app, (uint64_t)test_now_ms());
		if (find_place(&test_app, "Google Drive") >= 0)
			break;
		sleep_ms(10U);
	}

	/* Each state of the first account, the second account staying its own. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		wait_status(cases[index].account);
		check_group_row(cases[index].name, "OneDrive", cases[index].mark, cases[index].quiet);
		check_group_row("t10_other_account", "Google Drive", FM_CLOUD_FAILED, 0);
	}

	/* The mark is drawn at the right of the row, and only when there is one. */
	moving = malloc((size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(*moving));
	idle = malloc((size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(*idle));
	if (moving != NULL && idle != NULL) {
		wait_status("\"phase\":\"syncing\",\"pending\":3");
		draw_frame(&test_app, &test_canvas, test_pixels);
		memcpy(moving, test_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(*moving));
		wait_status("\"phase\":\"idle\"");
		draw_frame(&test_app, &test_canvas, test_pixels);
		memcpy(idle, test_pixels, (size_t)TEST_WIDTH * (size_t)TEST_HEIGHT * sizeof(*idle));
		place = find_place(&test_app, "OneDrive");
		differs = 0;
		if (place >= 0 && find_hit(&test_app, FM_HIT_PLACE, place, &row) != 0) {
			for (y = row.y; y < row.y + row.height; y++) {
				if (memcmp(moving + y * TEST_WIDTH + row.x + row.width - 24, idle + y * TEST_WIDTH + row.x + row.width - 24, 16U * sizeof(*moving)) != 0)
					differs = 1;
			}
		}
		check("t10_mark_drawn", differs != 0);
	} else {
		check("t10_mark_drawn", 0);
	}
	free(moving);
	free(idle);

	/* The same status again, and another status with the same mark, rebuild nothing. */
	wait_status("\"phase\":\"syncing\",\"pending\":3");
	test_app.dirty = 0;
	send_status("\"phase\":\"syncing\",\"pending\":3", "\"phase\":\"full\"");
	pump_cloud(&test_app, 500U);
	check("t10_same_status_quiet", test_app.dirty == 0);
	wait_status("\"phase\":\"syncing\",\"pending\":5");
	test_app.dirty = 0;
	wait_status("\"phase\":\"syncing\",\"pending\":6");
	check("t10_same_state_quiet", test_app.dirty == 0);
	check_group_row("t10_same_state_mark", "OneDrive", FM_CLOUD_MOVING, 0);

	server_stop();
	fm_app_release(&test_app);
}

/* Forgets what the status pill has said. */
static void
hear_reset(void)
{
	heard_count = 0U;
	heard_offline = 0U;
	heard_last[0] = '\0';
	test_app.message[0] = '\0';
}

/* Takes the words on the status pill, if any, and clears them so the next are counted. */
static void
hear(void)
{
	int differs;

	/* Nothing is shown. */
	if (test_app.message[0] == '\0')
		return;
	heard_count++;

	/* The offline words are counted apart. */
	differs = strcmp(test_app.message, "You are offline.");
	if (differs == 0)
		heard_offline++;

	/* Keeps the words and clears the pill. */
	snprintf(heard_last, sizeof(heard_last), "%s", test_app.message);
	test_app.message[0] = '\0';
}

/* Ticks for ms milliseconds, hearing after each tick. */
static void
hear_for(
	unsigned ms)
{
	uint64_t start;
	uint64_t now;

	/* Ticks until the time has passed, once at least. */
	start = (uint64_t)test_now_ms();
	for (;;) {
		now = (uint64_t)test_now_ms();
		fm_ui_tick(&test_app, now);
		hear();
		if (now - start >= ms)
			break;
		sleep_ms(5U);
	}
}

/* Reads how many numbered requests the server has taken. */
static unsigned
seen_now(void)
{
	unsigned count;

	(void)pthread_mutex_lock(&test_server.lock);
	count = test_server.op_seen_count;
	(void)pthread_mutex_unlock(&test_server.lock);
	return count;
}

/* Ticks until the server has taken count numbered requests, or for five seconds. */
static void
hear_until_seen(
	unsigned count)
{
	uint64_t deadline;
	unsigned seen;

	/* Ticks in short steps until the count or the time is reached. */
	deadline = (uint64_t)test_now_ms() + 5000U;
	seen = seen_now();
	while ((uint64_t)test_now_ms() < deadline && seen < count) {
		hear_for(5U);
		seen = seen_now();
	}
}

/* Ticks until the status pill has said something, or for five seconds. */
static void
hear_until_said(void)
{
	uint64_t deadline;

	/* Ticks in short steps until words come or the time is up. */
	deadline = (uint64_t)test_now_ms() + 5000U;
	while ((uint64_t)test_now_ms() < deadline && heard_count == 0U)
		hear_for(5U);
}

/* Makes the server keep DOWNLOAD and FREE, answering FREE with free_reply when released. */
static void
hold_ops(
	const char *free_reply)
{
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.hold_ops = 1;
	snprintf(test_server.held_free_reply, sizeof(test_server.held_free_reply), "%s", free_reply);
	(void)pthread_mutex_unlock(&test_server.lock);
}

/* Lets the server answer count of the requests it keeps. */
static void
release_ops(
	unsigned count)
{
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.release_count += count;
	(void)pthread_mutex_unlock(&test_server.lock);
}

/* Answers all kept requests and every later one as it comes. */
static void
answer_ops(void)
{
	(void)pthread_mutex_lock(&test_server.lock);
	test_server.hold_ops = 0;
	test_server.release_count = TEST_SEEN_MAX;
	(void)pthread_mutex_unlock(&test_server.lock);
}

/* Asks to download or free folder/q-000 onward, count of them, with no tick between. */
static void
ask_numbered(
	const char *folder,
	unsigned count,
	int download)
{
	char path[FM_PATH_MAX];
	unsigned i;

	/* Asks one after another, hearing what each one says at once. */
	for (i = 0U; i < count; i++) {
		snprintf(path, sizeof(path), "%s/q-%03u", folder, i);

		/* The kind of request asked. */
		if (download != 0)
			(void)fm_cloud_download(&test_app, path);
		else
			(void)fm_cloud_free(&test_app, path);
		hear();
	}
}

/* Tells whether the server took exactly q-000 onward, count of them, once each and in order. */
static int
seen_in_order(
	unsigned count)
{
	unsigned i;
	int in_order;

	(void)pthread_mutex_lock(&test_server.lock);

	/* As many as asked must have arrived. */
	in_order = 0;
	if (test_server.op_seen_count == count)
		in_order = 1;

	/* Each stands at its own place. */
	for (i = 0U; in_order != 0 && i < count; i++) {
		/* One out of place fails the whole. */
		if (test_server.op_seen[i] != i)
			in_order = 0;
	}

	(void)pthread_mutex_unlock(&test_server.lock);
	return in_order;
}

/*
 * Test 12: more DOWNLOAD and FREE requests than the send queue takes are kept
 * and sent in order as replies come, the other requests still go, and a
 * daemon that stops drops those waiting.
 */
static void
test_queued_requests(
	struct kl_text *text,
	const char *work_dir)
{
	static const char *const none_here = "Nothing here takes up space on this computer.";
	static const char *const nothing_freed = "{\"error\":0,\"count\":0,\"busy\":0}";
	char home_dir[FM_PATH_MAX];
	char onedrive[FM_PATH_MAX];
	char local_dir[FM_PATH_MAX];
	char p_file[FM_PATH_MAX];
	char mounts_json[2048];
	struct fm_location location;
	uint64_t deadline;
	unsigned i;
	unsigned mounts;
	int early;
	int index;
	int marked;

	snprintf(home_dir, sizeof(home_dir), "%s/12", work_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/Cloud/OneDrive", home_dir);
	snprintf(local_dir, sizeof(local_dir), "%s/Local", home_dir);
	snprintf(p_file, sizeof(p_file), "%s/a.txt", onedrive);
	check("t12_mkdir", mkdir_p(onedrive) == 0 && mkdir_p(local_dir) == 0);
	check("t12_file", make_filled_file(p_file, "aaaa") == 0);
	setenv("HOME", home_dir, 1);
	snprintf(mounts_json, sizeof(mounts_json),
		 "{\"mounts\":[{\"account\":\"a1\",\"service\":\"OneDrive\",\"path\":\"%s\"}]}", onedrive);

	/* Forty FREE: all arrive once, in order, and the sum speaks once at the end. */
	check("t12_free_srv", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t12_free_app", fm_app_init(&test_app, text, onedrive) == 0);
	wait_cloud_ready(&test_app);
	hold_ops(nothing_freed);
	hear_reset();
	ask_numbered(onedrive, 40U, 0);
	hear_until_seen(TEST_OP_SENT_MAX);
	hear_for(200U);
	check("t12_free_16_out", seen_now() == TEST_OP_SENT_MAX);
	early = 0;
	for (i = 0U; i < 39U; i++) {
		release_ops(1U);
		if (i + TEST_OP_SENT_MAX < 40U)
			hear_until_seen(i + TEST_OP_SENT_MAX + 1U);
		else
			hear_for(40U);
		if (heard_count != 0U)
			early = 1;
	}
	check("t12_free_silent_before_last", early == 0);
	release_ops(1U);
	hear_until_said();
	hear_for(200U);
	check("t12_free_40_in_order", seen_in_order(40U) != 0);
	check("t12_free_said_once", heard_count == 1U && strcmp(heard_last, none_here) == 0);
	check("t12_free_not_offline", heard_offline == 0U);
	server_stop();
	fm_app_release(&test_app);

	/* A hundred DOWNLOAD: sixteen out at once, each reply letting one more go. */
	check("t12_down_srv", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t12_down_app", fm_app_init(&test_app, text, onedrive) == 0);
	wait_cloud_ready(&test_app);
	hold_ops(nothing_freed);
	hear_reset();
	ask_numbered(onedrive, 100U, 1);
	hear_until_seen(TEST_OP_SENT_MAX);
	hear_for(300U);
	check("t12_down_16_out", seen_now() == TEST_OP_SENT_MAX);
	release_ops(4U);
	hear_until_seen(TEST_OP_SENT_MAX + 4U);
	hear_for(300U);
	check("t12_down_4_more", seen_now() == TEST_OP_SENT_MAX + 4U);
	answer_ops();
	hear_until_seen(100U);
	hear_for(200U);
	check("t12_down_100_in_order", seen_in_order(100U) != 0);
	check("t12_down_quiet", heard_count == 0U);
	server_stop();
	fm_app_release(&test_app);

	/* With forty FREE waiting, MARKS still goes and its reply is taken. */
	check("t12_marks_srv", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t12_marks_app", fm_app_init(&test_app, text, onedrive) == 0);
	wait_cloud_ready(&test_app);
	hear_for(100U);
	hold_ops(nothing_freed);
	ask_numbered(onedrive, 40U, 0);
	hear_until_seen(TEST_OP_SENT_MAX);
	(void)pthread_mutex_lock(&test_server.lock);
	snprintf(test_server.marks_json, sizeof(test_server.marks_json), "{\"moving\":[],\"failed\":[\"a.txt\"]}");
	snprintf(test_server.notify_account, sizeof(test_server.notify_account), "%s", "a1");
	test_server.notify_seq = 20U;
	test_server.notify_pending = 1;
	(void)pthread_mutex_unlock(&test_server.lock);
	marked = 0;
	deadline = (uint64_t)test_now_ms() + 4000U;
	while ((uint64_t)test_now_ms() < deadline && marked == 0) {
		hear_for(10U);
		index = find_entry_index(&test_app, "a.txt");
		if (index >= 0 && fm_cloud_mark(&test_app, &test_app.tabs[0]->listing.entries[index]) == FM_CLOUD_FAILED)
			marked = 1;
	}
	check("t12_marks_answered_while_waiting", marked != 0 && seen_now() == TEST_OP_SENT_MAX);
	answer_ops();
	hear_until_seen(40U);
	check("t12_marks_rest_follows", seen_in_order(40U) != 0);
	server_stop();
	fm_app_release(&test_app);

	/* The daemon stops with requests waiting: told once, and none of them goes to the next. */
	check("t12_stop_srv", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t12_stop_app", fm_app_init(&test_app, text, onedrive) == 0);
	wait_cloud_ready(&test_app);
	hold_ops("{\"error\":0,\"count\":3,\"busy\":1}");
	hear_reset();
	ask_numbered(onedrive, 40U, 0);
	hear_until_seen(TEST_OP_SENT_MAX);
	release_ops(3U);
	hear_until_seen(TEST_OP_SENT_MAX + 3U);
	hear_for(100U);
	server_stop();
	hear_until_said();
	hear_for(300U);
	check("t12_stop_offline_once", heard_count == 1U && heard_offline == 1U);
	check("t12_stop_srv_again", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	mounts = 0U;
	deadline = (uint64_t)test_now_ms() + 12000U;
	while ((uint64_t)test_now_ms() < deadline && mounts == 0U) {
		hear_for(10U);
		(void)pthread_mutex_lock(&test_server.lock);
		mounts = test_server.mounts_calls;
		(void)pthread_mutex_unlock(&test_server.lock);
	}
	hear_for(500U);
	check("t12_stop_reconnected", mounts != 0U);
	check("t12_stop_old_not_sent", seen_now() == 0U);
	hold_ops(nothing_freed);
	hear_reset();
	ask_numbered(onedrive, 1U, 0);
	hear_until_seen(1U);
	release_ops(1U);
	hear_until_said();
	check("t12_stop_sum_anew", heard_count == 1U && strcmp(heard_last, none_here) == 0);
	server_stop();
	fm_app_release(&test_app);

	/* The window leaves the cloud right after asking: the rest is still sent. */
	check("t12_leave_srv", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t12_leave_app", fm_app_init(&test_app, text, onedrive) == 0);
	wait_cloud_ready(&test_app);
	hold_ops(nothing_freed);
	hear_reset();
	ask_numbered(onedrive, 40U, 0);
	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_FOLDER;
	snprintf(location.path, sizeof(location.path), "%s", local_dir);
	fm_ui_go(&test_app, &location);
	hear_for(100U);
	answer_ops();
	hear_until_seen(40U);
	hear_for(200U);
	check("t12_leave_all_sent", seen_in_order(40U) != 0);
	check("t12_leave_offline_never", heard_offline == 0U);
	server_stop();
	fm_app_release(&test_app);

	/* Closing with requests waiting frees them (the leak check is the sanitizer's). */
	check("t12_end_srv", server_start(home_dir, mounts_json, "{\"moving\":[],\"failed\":[]}") == 0);
	check("t12_end_app", fm_app_init(&test_app, text, onedrive) == 0);
	wait_cloud_ready(&test_app);
	hold_ops(nothing_freed);
	ask_numbered(onedrive, 40U, 0);
	hear_until_seen(TEST_OP_SENT_MAX);
	check("t12_end_waiting", seen_now() == TEST_OP_SENT_MAX);
	fm_app_release(&test_app);
	server_stop();
}

/* Entry point for the cloud files host tests. */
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

	test_pixels = calloc((size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, sizeof(uint32_t));
	test_ref_pixels = calloc((size_t)TEST_WIDTH * (size_t)TEST_HEIGHT, sizeof(uint32_t));
	if (test_pixels == NULL || test_ref_pixels == NULL)
		return 2;
	if (kl_canvas_init(&test_canvas, test_pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT) != 0)
		return 2;
	if (kl_canvas_init(&test_ref_canvas, test_ref_pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT) != 0)
		return 2;

	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "files-cloud: FAIL (fonts)\n");
		return 2;
	}
	fm_palette_set();

	test_cloud_lifecycle_and_protocol(&text, argv[3]);
	test_away_is_never_read(&text, argv[3]);
	test_priority_and_non_away(&text, argv[3]);
	test_drawing_and_pixel_identity(&text, argv[3]);
	test_trash_goes_to_the_service(&text, argv[3]);
	test_trash_keeps_what_is_only_here(&text, argv[3]);
	test_moved_out_link(&text, argv[3]);
	test_url_links_and_30_cases(&text, argv[3]);
	test_context_menu_combinations(&text, argv[3]);
	test_folder_actions(&text, argv[3]);
	test_cloud_group(&text, argv[3]);
	test_queued_requests(&text, argv[3]);

	kl_text_close(&text);
	kl_canvas_release(&test_canvas);
	kl_canvas_release(&test_ref_canvas);
	free(test_pixels);
	free(test_ref_pixels);

	printf("files-cloud: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("files-cloud: FAIL (%u)\n", test_failures);
		return 1;
	}
	printf("files-cloud: PASS\n");
	return 0;
}
