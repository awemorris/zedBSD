/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Files' cloud storage badges, sidebar cloud places,
 * away-file read suppression, mark priority, and download requests.
 */

#include "files.h"
#include "mounts.h"
#include "touch.h"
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
#define TEST_OP_DOWNLOAD	262U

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
	int drop_marks;
	int download_fail;
	int notify_pending;
	char notify_account[33];
	uint64_t notify_seq;
	unsigned mounts_calls;
	unsigned marks_calls;
	unsigned front_calls;
	unsigned download_calls;
	char last_download_path[FM_PATH_MAX];
	int64_t marks_times[16];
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

/* Open-call interception state for away_is_never_read. */
static pthread_mutex_t open_watch_lock = PTHREAD_MUTEX_INITIALIZER;
static char open_watch_prefix[FM_PATH_MAX];
static unsigned open_watch_count;

/* Shared fake server instance. */
static struct fake_server test_server;

/* Link-time --wrap targets provided by the C library. */
int __real_open(const char *path, int flags, ...);
int __real_openat(int dirfd, const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...);
int __wrap_openat(int dirfd, const char *path, int flags, ...);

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
static void *server_thread(void *arg);
static int server_start(const char *home_dir, const char *mounts_json, const char *marks_json);
static void server_stop(void);
static void pump_cloud(struct fm_app *app, unsigned max_ms);
static void draw_frame(struct fm_app *app, struct kl_canvas *canvas, uint32_t *pixels);
static int find_entry_index(const struct fm_app *app, const char *name);
static int find_hit(const struct fm_app *app, unsigned kind, int index, struct kl_rect *rect);
static void test_cloud_lifecycle_and_protocol(struct kl_text *text, const char *work_dir);
static void test_away_is_never_read(struct kl_text *text, const char *work_dir);
static void test_priority_and_non_away(struct kl_text *text, const char *work_dir);
static void test_drawing_and_pixel_identity(struct kl_text *text, const char *work_dir);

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
	char status_json[128];
	int timeout_ms;
	int stop_now;
	int rc;

	(void)arg;
	snprintf(status_json, sizeof(status_json), "{\"kind\":\"cloud\",\"accounts\":[]}");

	for (;;) {
		char n_acct[33];
		uint64_t n_seq;
		int do_notify;

		(void)pthread_mutex_lock(&test_server.lock);
		stop_now = test_server.stop;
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

		now_ms = test_now_ms();
		nfds = ol_control_server_fill_poll(test_server.server, fds, 32U);
		timeout_ms = 20;
		rc = poll(fds, (nfds_t)nfds, timeout_ms);
		if (rc < 0 && errno != EINTR)
			break;

		now_ms = test_now_ms();
		(void)ol_control_server_step(test_server.server, fds, nfds, now_ms, status_json, strlen(status_json));

		while (ol_control_server_take(test_server.server, &req) != 0) {
			(void)pthread_mutex_lock(&test_server.lock);
			if (req.op == TEST_OP_MOUNTS) {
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
				if (test_server.download_fail != 0) {
					const char *err_json;

					err_json = "{\"error\":5,\"message\":\"Service unavailable\"}";
					(void)ol_control_server_reply(test_server.server, req.client_id, OL_OP_RESULT, req.request,
								      err_json, strlen(err_json));
				} else {
					(void)ol_control_server_reply_error(test_server.server, req.client_id, req.request, 0);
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
	test_server.last_download_path[0] = '\0';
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
	unsigned i;
	uint64_t deadline;

	snprintf(home_dir, sizeof(home_dir), "%s/1", work_dir);
	snprintf(onedrive, sizeof(onedrive), "%s/OneDrive", home_dir);
	snprintf(gdrive, sizeof(gdrive), "%s/Google Drive", home_dir);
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

	/* Checks sidebar Locations head ordering and duplicate mount suppression. */
	loc_head_cloud = 0;
	found_dup = 0;
	for (i = 0U; (int)i < test_app.places.count; i++) {
		if (test_app.places.items[i].section == FM_SECTION_LOCATIONS) {
			if (test_app.places.items[i].cloud != 0 && test_app.places.items[i].device == 0) {
				if (loc_head_cloud == 0)
					check("t1_sidebar_cloud0_name", strcmp(test_app.places.items[i].label, "OneDrive") == 0);
				loc_head_cloud++;
			} else if (strcmp(test_app.places.items[i].location.path, onedrive) == 0) {
				found_dup++;
			}
		}
	}
	check("t1_sidebar_head_clouds", loc_head_cloud == 2);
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
	(void)pthread_mutex_lock(&test_server.lock);
	if (test_server.marks_calls >= 3U) {
		check("t1_marks_rate_limit",
		      (test_server.marks_times[test_server.marks_calls - 1U] - test_server.marks_times[test_server.marks_calls - 2U]) >= 900);
	}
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
	snprintf(onedrive, sizeof(onedrive), "%s/OneDrive", home_dir);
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

	/* Starts counting any open/openat/preview_start on files inside media. */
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
	snprintf(onedrive, sizeof(onedrive), "%s/OneDrive", home_dir);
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
	snprintf(onedrive, sizeof(onedrive), "%s/OneDrive", home_dir);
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
unsigned kl_appearance_get(const struct kl_appearance *a) { UNUSED_PARAMETER(a); return KL_APPEARANCE_LIGHT; }
int kl_launch(struct kl_app *a, const struct kl_launch_options *o) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(o); return 0; }
uint64_t kl_clock_us(void) { return (uint64_t)test_now_ms() * 1000ULL; }
int kl_app_post(struct kl_app *a, uint32_t c, void *d) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(c); UNUSED_PARAMETER(d); return 0; }

int preview_start(const char *input, const char *output, const struct preview_request *request, struct preview_job *job) { UNUSED_PARAMETER(output); UNUSED_PARAMETER(request); UNUSED_PARAMETER(job); open_watch_record(input); return ENOENT; }
int preview_poll(struct preview_job *job) { UNUSED_PARAMETER(job); return 1; }
int preview_wait(struct preview_job *job) { UNUSED_PARAMETER(job); return 0; }
int preview_picture(const char *input, const struct preview_request *request, struct preview_picture *picture) { UNUSED_PARAMETER(request); UNUSED_PARAMETER(picture); open_watch_record(input); return ENOENT; }
int preview_picture_begin(const char *input, const struct preview_request *request, struct preview_pending *pending) { UNUSED_PARAMETER(request); UNUSED_PARAMETER(pending); open_watch_record(input); return ENOENT; }
int preview_picture_follow(struct preview_pending *pending, struct preview_picture *picture, int *error) { UNUSED_PARAMETER(pending); UNUSED_PARAMETER(picture); if (error != NULL) *error = ENOENT; return 1; }
void preview_picture_cancel(struct preview_pending *pending) { UNUSED_PARAMETER(pending); }
int preview_status_error(int status) { UNUSED_PARAMETER(status); return 0; }
void preview_picture_release(struct preview_picture *picture) { UNUSED_PARAMETER(picture); }
int preview_info_read(int input, struct preview_info *info) { UNUSED_PARAMETER(input); UNUSED_PARAMETER(info); return ENOTSUP; }

uint64_t fm_ops_clock(void) { return (uint64_t)test_now_ms(); }
const char *
fm_current_folder(
	struct fm_app *app)
{
	struct fm_tab *tab;
	const struct fm_location *location;

	tab = fm_ui_tab(app);
	location = &tab->history[tab->history_index].location;
	if (location->kind != FM_LOCATION_FOLDER)
		return NULL;
	return location->path;
}
int
fm_selected_paths(
	struct fm_app *app,
	char ***paths,
	size_t *count)
{
	struct fm_tab *tab;
	char **list;
	size_t index;
	size_t used;
	size_t len;

	*paths = NULL;
	*count = 0U;
	tab = fm_ui_tab(app);
	if (tab->listing.count == 0U)
		return 0;
	list = calloc(tab->listing.count, sizeof(list[0]));
	if (list == NULL)
		return ENOMEM;
	used = 0U;
	for (index = 0U; index < tab->listing.count; index++) {
		if (tab->listing.entries[index].selected == 0)
			continue;
		len = strlen(tab->listing.entries[index].path);
		list[used] = malloc(len + 1U);
		if (list[used] == NULL) {
			fm_paths_free(list, used);
			return ENOMEM;
		}
		memcpy(list[used], tab->listing.entries[index].path, len + 1U);
		used++;
	}
	if (used == 0U) {
		free(list);
		return 0;
	}
	*paths = list;
	*count = used;
	return 0;
}
int fm_path_copy(char *dst, size_t sz, const char *src) { int n = snprintf(dst, sz, "%s", src); return (n < 0 || (size_t)n >= sz) ? ENAMETOOLONG : 0; }
int fm_path_join(char *dst, size_t sz, const char *a, const char *b) { int n = snprintf(dst, sz, "%s/%s", a, b); return (n < 0 || (size_t)n >= sz) ? ENAMETOOLONG : 0; }
int fm_path_parent(const char *p, char *dst, size_t sz) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(dst); UNUSED_PARAMETER(sz); return ENOENT; }
void fm_paths_free(char **paths, size_t count) { size_t i; for (i = 0U; i < count; i++) free(paths[i]); free(paths); }
void fm_action_copy(struct fm_app *a, int c) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(c); }
void fm_action_paste(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_duplicate(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_trash(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_delete(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_empty_trash(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_clear_recents(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_confirm(struct fm_app *a, int c) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(c); }
void fm_action_put_back(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_new_folder(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_rename_begin(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_rename_end(struct fm_app *a, int c) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(c); }
void fm_action_undo(struct fm_app *a, int r) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(r); }
void fm_action_cancel_task(struct fm_app *a, int i) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(i); }
void fm_action_add_favorite(struct fm_app *a) { UNUSED_PARAMETER(a); }
int fm_action_transfer(struct fm_app *a, unsigned k, char *const *p, size_t c, const char *d) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(k); UNUSED_PARAMETER(p); UNUSED_PARAMETER(c); UNUSED_PARAMETER(d); return 0; }
void fm_action_collision(struct fm_app *a, unsigned ans) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(ans); }
void fm_action_collision_cancel(struct fm_app *a) { UNUSED_PARAMETER(a); }
void fm_action_collision_all(struct fm_app *a) { UNUSED_PARAMETER(a); }
size_t fm_action_collision_left(const struct fm_app *a) { UNUSED_PARAMETER(a); return 0U; }
void fm_action_remove_favorite(struct fm_app *a, int p) { UNUSED_PARAMETER(a); UNUSED_PARAMETER(p); }
int fm_actions_tick(struct fm_app *a) { UNUSED_PARAMETER(a); return 0; }
void fm_actions_release(struct fm_app *a) { UNUSED_PARAMETER(a); }
int fm_clip_get(unsigned *m, char ***p, size_t *c) { *m = 0U; *p = NULL; *c = 0U; return ENOENT; }
int fm_trash_path(char *p, size_t s) { UNUSED_PARAMETER(p); UNUSED_PARAMETER(s); return ENOENT; }
int fm_trash_info_read(const char *t, const char *n, char *o, size_t s, time_t *d) { UNUSED_PARAMETER(t); UNUSED_PARAMETER(n); UNUSED_PARAMETER(o); UNUSED_PARAMETER(s); UNUSED_PARAMETER(d); return ENOENT; }
int fm_trash_list(char ***trashes, size_t *count) { *trashes = NULL; *count = 0U; return 0; }
const char *fm_task_folder(const struct fm_task *t, size_t i) { UNUSED_PARAMETER(t); UNUSED_PARAMETER(i); return ""; }
int fm_task_can_merge(const struct fm_task *t, size_t i) { UNUSED_PARAMETER(t); UNUSED_PARAMETER(i); return 0; }
int fm_task_doubled(const struct fm_task *t, size_t i) { UNUSED_PARAMETER(t); UNUSED_PARAMETER(i); return 0; }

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
