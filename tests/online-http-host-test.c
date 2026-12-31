/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for userland/desktop/libonline/tls.[ch] and http.[ch].
 *
 * Scenarios invoked by tests/online-http-host-test.sh:
 *   roundtrip   - framing (Content-Length, chunked, clean/unclean EOF), 204,
 *                 304, 1xx skipping, PATCH JSON, auth, headers, Retry-After,
 *                 DAV joining, request-id filtering
 *   certs       - wrong host, expired cert, unknown CA, TLS 1.1 refusal
 *                 (all with sent == 0), and CA file mtime reload
 *   limits      - +1 over URL, header count, request head, response head,
 *                 response lines, body cap, chunk overflow, host allowlist
 *   sent        - closed port (sent=0), drop-before-reply (sent=1, status=0),
 *                 mid-body disconnect (sent=1, status=200/502)
 *   stream32    - 32 MiB file upload & download verification, short body_file
 *                 EIO (sent=1), output_max enforcement
 *   rss32       - plain (non-sanitizer) 32 MiB upload & download RSS bound
 *                 (max RSS delta <= 24 MiB)
 *   range       - 206 matching start, wrong start (EPROTO), missing header
 *                 (EPROTO), 200 -> ESPIPE leaving output file untouched
 *   redirect    - cross-host Authorization strip, A->B->A sticky strip,
 *                 http:// rejection, redirect loop, Range preserved, POST
 *                 not followed
 *   pool        - 10 GETs over 1 TLS connection, silent drop retry for GET,
 *                 idle-close recovery, POST fresh conn and no retry (hits <= 1)
 *   cancel      - cross-thread cancel within 200 ms during connect/headers/body
 *   cancel_tsan - TSan cancellation plus concurrent SSL_CTX cache stress
 *   errbody     - 404 (>64 KiB) and 500 bodies kept in memory <= 64 KiB while
 *                 output file stays byte-for-byte unchanged
 */

#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/tls.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* Streaming 32 MiB test dimensions matching online-http-stub.py. */
#define STREAM_BLOCK_SIZE	65536U
#define STREAM_BLOCKS		512U
#define STREAM_TOTAL_BYTES	((uint64_t)STREAM_BLOCK_SIZE * (uint64_t)STREAM_BLOCKS)

/* Failure counter reported in exit status. */
static unsigned test_failures;

/* Shared deterministic pattern buffer (64 KiB + 256 bytes) for 32 MiB checks. */
static unsigned char pattern_2x[STREAM_BLOCK_SIZE + 256U];

/*
 * Arguments passed to a cancellation helper thread in cancellation tests.
 */
struct cancel_job {
	struct ol_cancel *cancel;
	int delay_ms;
	int wait_signal;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	int ready;
	int64_t triggered_at;
};

/*
 * Progress callback state verifying monotonic updates during streaming tests.
 */
struct progress_state {
	uint64_t calls;
	uint64_t last_done;
	uint64_t last_total;
	int monotonic_ok;
};

/*
 * Shared state for multi-threaded TSan stress workers.
 */
struct tsan_worker_arg {
	const char *ca_file;
	unsigned main_port;
	unsigned stall_port;
	int id;
	int failed;
};

#define CHECK(condition)	test_check((condition) != 0, __LINE__, #condition)

static void test_check(int condition, int line, const char *expr);
static void init_pattern(void);
static void sleep_ms(int ms);
static void *cancel_thread_fn(void *arg);
static void cancel_on_progress(void *context, uint64_t done, uint64_t total);
static void progress_cb(void *context, uint64_t done, uint64_t total);
static int extract_int_field(const char *json, const char *key, int *out);
static int write_sentinel_file(const char *path, const unsigned char *data, size_t len, int *fd_out);
static int verify_file_exact(int fd, const unsigned char *expected, size_t len);
static int copy_file_path(const char *src, const char *dst);
static int scenario_roundtrip(const char *ca_file, unsigned port);
static int scenario_certs(const char *ca_file, const char *other_ca, const char *dir, unsigned good_port, unsigned wrong_port, unsigned expired_port, unsigned unknown_port, unsigned tls11_port);
static int scenario_limits(const char *ca_file, unsigned port);
static int scenario_sent(const char *ca_file, unsigned port, unsigned closed_port);
static int scenario_stream32(const char *ca_file, const char *dir, unsigned port, int check_rss);
static int scenario_range(const char *ca_file, const char *dir, unsigned port);
static int scenario_redirect(const char *ca_file, unsigned port);
static int scenario_pool(const char *ca_file, unsigned port);
static int run_cancel_case(struct ol_http *http, const char *url, int wait_for_body, int delay_ms, int expect_sent, int expect_status);
static int scenario_cancel(const char *ca_file, unsigned main_port, unsigned stall_port);
static void *tsan_worker_fn(void *arg);
static int scenario_cancel_tsan(const char *ca_file, unsigned main_port, unsigned stall_port);
static int scenario_errbody(const char *ca_file, const char *dir, unsigned port);

/*
 * Entry point selecting one host test scenario by name.
 */
int
main(
	int argc,
	char **argv)
{
	const char *mode;
	int status;

	/* Ignores SIGPIPE so closed peer sockets return errors cleanly. */
	(void)signal(SIGPIPE, SIG_IGN);
	init_pattern();

	/* Requires a scenario name argument. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s <scenario> ...\n", argv[0]);
		return 2;
	}
	mode = argv[1];
	status = 1;

	/* Dispatches the requested scenario. */
	if (strcmp(mode, "roundtrip") == 0 && argc == 4) {
		status = scenario_roundtrip(argv[2], (unsigned)atoi(argv[3]));
	} else if (strcmp(mode, "certs") == 0 && argc == 10) {
		status = scenario_certs(argv[2],
					argv[3],
					argv[4],
					(unsigned)atoi(argv[5]),
					(unsigned)atoi(argv[6]),
					(unsigned)atoi(argv[7]),
					(unsigned)atoi(argv[8]),
					(unsigned)atoi(argv[9]));
	} else if (strcmp(mode, "limits") == 0 && argc == 4) {
		status = scenario_limits(argv[2], (unsigned)atoi(argv[3]));
	} else if (strcmp(mode, "sent") == 0 && argc == 5) {
		status = scenario_sent(argv[2], (unsigned)atoi(argv[3]), (unsigned)atoi(argv[4]));
	} else if (strcmp(mode, "stream32") == 0 && argc == 5) {
		status = scenario_stream32(argv[2], argv[3], (unsigned)atoi(argv[4]), 0);
	} else if (strcmp(mode, "rss32") == 0 && argc == 5) {
		status = scenario_stream32(argv[2], argv[3], (unsigned)atoi(argv[4]), 1);
	} else if (strcmp(mode, "range") == 0 && argc == 5) {
		status = scenario_range(argv[2], argv[3], (unsigned)atoi(argv[4]));
	} else if (strcmp(mode, "redirect") == 0 && argc == 4) {
		status = scenario_redirect(argv[2], (unsigned)atoi(argv[3]));
	} else if (strcmp(mode, "pool") == 0 && argc == 4) {
		status = scenario_pool(argv[2], (unsigned)atoi(argv[3]));
	} else if (strcmp(mode, "cancel") == 0 && argc == 5) {
		status = scenario_cancel(argv[2], (unsigned)atoi(argv[3]), (unsigned)atoi(argv[4]));
	} else if (strcmp(mode, "cancel_tsan") == 0 && argc == 5) {
		status = scenario_cancel_tsan(argv[2], (unsigned)atoi(argv[3]), (unsigned)atoi(argv[4]));
	} else if (strcmp(mode, "errbody") == 0 && argc == 5) {
		status = scenario_errbody(argv[2], argv[3], (unsigned)atoi(argv[4]));
	} else {
		fprintf(stderr, "unknown scenario or bad argc: %s (%d)\n", mode, argc);
		return 2;
	}

	/* Reports per-scenario failure count and exits non-zero on any failure. */
	printf("%s: %u failures\n", mode, test_failures);
	if (status != 0 || test_failures != 0U)
		return 1;

	/* Succeeded: all checks in this scenario passed. */
	return 0;
}

/* Records one test assertion failure with its source line. */
static void
test_check(
	int condition,
	int line,
	const char *expr)
{
	/* Logs only line number and assertion text (no secrets or URLs). */
	if (condition == 0) {
		printf("FAIL line %d: %s\n", line, expr);
		test_failures++;
	}
}

/* Fills the deterministic 64 KiB + 256 byte pattern buffer matching the stub. */
static void
init_pattern(
	void)
{
	size_t index;

	/* Computes ((i * 131 + 17) & 0xff) for each byte. */
	for (index = 0U; index < sizeof(pattern_2x); index++)
		pattern_2x[index] = (unsigned char)((index * 131U + 17U) & 0xffU);
}

/* Sleeps for ms milliseconds using nanosleep. */
static void
sleep_ms(
	int ms)
{
	struct timespec req;

	/* Splits milliseconds into seconds and nanoseconds. */
	req.tv_sec = ms / 1000;
	req.tv_nsec = (long)(ms % 1000) * 1000000L;
	(void)nanosleep(&req, NULL);
}

/* Triggers ol_cancel_set after a delay or a progress signal and records the exact trigger time. */
static void *
cancel_thread_fn(
	void *arg)
{
	struct cancel_job *job;

	job = (struct cancel_job *)arg;
	if (job->wait_signal != 0) {
		(void)pthread_mutex_lock(&job->lock);
		while (job->ready == 0)
			(void)pthread_cond_wait(&job->cond, &job->lock);
		(void)pthread_mutex_unlock(&job->lock);
	} else {
		sleep_ms(job->delay_ms);
	}
	job->triggered_at = ol_clock_ms();
	ol_cancel_set(job->cancel);

	/* Succeeded: cancellation signaled. */
	return NULL;
}

/* Wakes the cancellation helper thread once the first response body bytes arrive. */
static void
cancel_on_progress(
	void *context,
	uint64_t done,
	uint64_t total)
{
	struct cancel_job *job;

	(void)total;
	job = (struct cancel_job *)context;
	if (done == 0U)
		return;
	(void)pthread_mutex_lock(&job->lock);
	if (job->ready == 0) {
		job->ready = 1;
		(void)pthread_cond_signal(&job->cond);
	}
	(void)pthread_mutex_unlock(&job->lock);
}

/* Records streaming progress updates and checks monotonic non-decreasing done. */
static void
progress_cb(
	void *context,
	uint64_t done,
	uint64_t total)
{
	struct progress_state *state;

	/* Checks monotonic progress and updates counters. */
	state = (struct progress_state *)context;
	if (done < state->last_done)
		state->monotonic_ok = 0;
	state->last_done = done;
	state->last_total = total;
	state->calls++;
}

/* Extracts a simple integer JSON member value (e.g. "conn_id":1) from stub output. */
static int
extract_int_field(
	const char *json,
	const char *key,
	int *out)
{
	char needle[64];
	const char *pos;
	char *end;
	long val;

	/* Searches for "\"key\":" and parses the decimal integer following it. */
	if (json == NULL)
		return -1;
	(void)snprintf(needle, sizeof(needle), "\"%s\":", key);
	pos = strstr(json, needle);
	if (pos == NULL)
		return -1;
	pos += strlen(needle);
	val = strtol(pos, &end, 10);
	if (end == pos)
		return -1;
	*out = (int)val;

	/* Succeeded: integer extracted. */
	return 0;
}

/* Creates a test file initialized with sentinel bytes and returns its open rw fd. */
static int
write_sentinel_file(
	const char *path,
	const unsigned char *data,
	size_t len,
	int *fd_out)
{
	int fd;
	ssize_t put;

	/* Opens the file 0600 and writes the initial sentinel bytes. */
	fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;
	put = pwrite(fd, data, len, 0);
	if (put != (ssize_t)len) {
		(void)close(fd);
		return EIO;
	}
	*fd_out = fd;

	/* Succeeded: sentinel file ready. */
	return 0;
}

/* Verifies that fd has exact length len and contents matching expected byte-for-byte. */
static int
verify_file_exact(
	int fd,
	const unsigned char *expected,
	size_t len)
{
	struct stat info;
	unsigned char *buf;
	ssize_t got;
	int status;
	int eq;

	/* Checks exact file size first. */
	status = fstat(fd, &info);
	if (status != 0 || (size_t)info.st_size != len)
		return 0;
	if (len == 0U)
		return 1;
	buf = malloc(len);
	if (buf == NULL)
		return 0;
	got = pread(fd, buf, len, 0);
	eq = 0;
	if (got == (ssize_t)len && memcmp(buf, expected, len) == 0)
		eq = 1;
	free(buf);

	/* Succeeded: reports byte-for-byte equality. */
	return eq;
}

/* Copies src file bytes to dst file atomically in place for CA mtime reload testing. */
static int
copy_file_path(
	const char *src,
	const char *dst)
{
	unsigned char buf[4096];
	int in_fd;
	int out_fd;
	ssize_t got;
	ssize_t put;

	/* Opens source and truncates/creates destination. */
	in_fd = open(src, O_RDONLY | O_CLOEXEC);
	if (in_fd < 0)
		return errno;
	out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (out_fd < 0) {
		(void)close(in_fd);
		return errno;
	}

	/* Streams bytes across. */
	for (;;) {
		got = read(in_fd, buf, sizeof(buf));
		if (got == 0)
			break;
		if (got < 0) {
			(void)close(in_fd);
			(void)close(out_fd);
			return errno;
		}
		put = write(out_fd, buf, (size_t)got);
		if (put != got) {
			(void)close(in_fd);
			(void)close(out_fd);
			return EIO;
		}
	}
	(void)close(in_fd);
	(void)close(out_fd);

	/* Succeeded: destination file overwritten. */
	return 0;
}

/* Suite 1: framing modes, 204/304, 1xx, PATCH JSON, auth, headers, Retry-After, DAV, request-id. */
static int
scenario_roundtrip(
	const char *ca_file,
	unsigned port)
{
	struct ol_http *http;
	struct ol_request req;
	struct ol_reply reply;
	struct ol_header hdrs[2];
	char url[256];
	char host_pat[64];
	const char *hosts[1];
	const char *patch_json;
	int error;

	/* Opens one HTTP client context pinned to the test CA. */
	http = NULL;
	error = ol_http_open(ca_file, &http);
	CHECK(error == 0 && http != NULL);
	if (error != 0)
		return 1;
	(void)snprintf(host_pat, sizeof(host_pat), "127.0.0.1:%u", port);
	hosts[0] = host_pat;

	/* 1a. Content-Length + Content-Type + ETag + request-id printable filter + DAV + Retry-After + Range. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-cl", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0);
	CHECK(reply.status == 200);
	CHECK(reply.sent == 1);
	CHECK(reply.length == 11U && reply.body != NULL && strcmp(reply.body, "hello world") == 0);
	CHECK(strcmp(reply.type, "application/json") == 0);
	CHECK(strcmp(reply.etag, "\"v1-etag\"") == 0);
	CHECK(strcmp(reply.request, "req-ok-42!") == 0);
	CHECK(strcmp(reply.dav, "1, 2,calendar-access, sync-collection") == 0);
	CHECK(reply.has_retry_after == 1 && reply.retry_after == 120U);
	CHECK(strcmp(reply.range, "bytes=0-99") == 0);
	ol_reply_clear(&reply);

	/* 1b. Chunked transfer coding with extension and trailer. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-chunked", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0);
	CHECK(reply.status == 200 && reply.length == 15U && strcmp(reply.body, "chunked-body-ok") == 0);
	CHECK(strcmp(reply.type, "text/plain") == 0);
	ol_reply_clear(&reply);

	/* 1c. Close-delimited body with clean TLS close_notify succeeds. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-eof", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0);
	CHECK(reply.status == 200 && reply.length == 12U && strcmp(reply.body, "eof-clean-ok") == 0);
	ol_reply_clear(&reply);

	/* 1d. Close-delimited body WITHOUT TLS close_notify fails with EPROTO. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/bad-unclean-eof", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO);
	CHECK(reply.sent == 1 && reply.status == 200);
	ol_reply_clear(&reply);

	/* 1e. 204 No Content and 304 Not Modified carry no body. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-204", port);
	req.method = "DELETE";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 204 && reply.length == 0U && strcmp(reply.etag, "\"etag-204\"") == 0);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-304", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 304 && reply.length == 0U);
	ol_reply_clear(&reply);

	/* 1f. 1xx interim responses (100 + 103) skipped; 101 and >8 1xx rejected with EPROTO. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-1xx", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && strcmp(reply.body, "1xx-ok") == 0);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/bad-101", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.sent == 1);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/bad-1xx-9", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.sent == 1);
	ol_reply_clear(&reply);

	/* 1g. PATCH JSON with Bearer auth and custom headers echoed by stub. */
	patch_json = "{\"op\":\"replace\",\"count\":7}";
	hdrs[0].name = "Content-Type";
	hdrs[0].value = "application/json";
	hdrs[1].name = "X-Custom";
	hdrs[1].value = "alpha-42";
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/echo", port);
	req.method = "PATCH";
	req.url = url;
	req.hosts = hosts;
	req.host_count = 1U;
	req.auth = OL_AUTH_BEARER;
	req.secret = "test-tok-1";
	req.headers = hdrs;
	req.header_count = 2U;
	req.body = patch_json;
	req.body_length = strlen(patch_json);
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && reply.body != NULL);
	if (reply.body != NULL) {
		CHECK(strstr(reply.body, "\"method\":\"PATCH\"") != NULL);
		CHECK(strstr(reply.body, "\"auth_kind\":\"bearer\"") != NULL);
		CHECK(strstr(reply.body, "\"auth_ok\":true") != NULL);
		CHECK(strstr(reply.body, "\"accept_encoding\":\"identity\"") != NULL);
		CHECK(strstr(reply.body, "\"x_custom\":\"alpha-42\"") != NULL);
		CHECK(strstr(reply.body, "\\\"count\\\":7") != NULL);
	}
	ol_reply_clear(&reply);

	/* 1h. Basic auth encoding ("user:pass" -> "Basic dXNlcjpwYXNz") with PROPFIND. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/echo", port);
	req.method = "PROPFIND";
	req.url = url;
	req.hosts = hosts;
	req.host_count = 1U;
	req.auth = OL_AUTH_BASIC;
	req.user = "user";
	req.secret = "pass";
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && reply.body != NULL);
	if (reply.body != NULL) {
		CHECK(strstr(reply.body, "\"method\":\"PROPFIND\"") != NULL);
		CHECK(strstr(reply.body, "\"auth_kind\":\"basic\"") != NULL);
		CHECK(strstr(reply.body, "\"auth_ok\":true") != NULL);
	}
	ol_reply_clear(&reply);

	/* 1i. Retry-After 24h cap, IMF-fixdate parsing, long DAV truncation, Content-Length rules. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/retry-after-cap", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 429 && reply.has_retry_after == 1 && reply.retry_after == 86400U);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/retry-after-imf", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 503 && reply.has_retry_after == 1);
	CHECK(reply.retry_after >= 60U && reply.retry_after <= 180U);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/dav-long", port);
	req.method = "REPORT";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 207 && strlen(reply.dav) == 255U);
	CHECK(reply.dav[160] == ',' && reply.dav[161] == 'b');
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/dup-cl-same", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && strcmp(reply.body, "12345") == 0);
	ol_reply_clear(&reply);

	/* The same length said twice is refused where the caller asks for one only. */
	ol_request_init(&req);
	req.method = "GET";
	req.url = url;
	req.one_length = 1;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.sent == 1 && reply.status == 200 && reply.cut == 0);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/dup-cl-diff", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.sent == 1 && reply.status == 200);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/cl-and-chunked", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.sent == 1 && reply.status == 200);
	ol_reply_clear(&reply);

	ol_http_close(http);
	return 0;
}

/* Suite 2: bad certs (unknown CA, expired, wrong host), TLS 1.1 refusal and CA mtime reload. */
static int
scenario_certs(
	const char *ca_file,
	const char *other_ca,
	const char *dir,
	unsigned good_port,
	unsigned wrong_port,
	unsigned expired_port,
	unsigned unknown_port,
	unsigned tls11_port)
{
	struct ol_http *http;
	struct ol_http *reload_http;
	struct ol_request req;
	struct ol_reply reply;
	struct timespec times[2];
	char url[256];
	char dynamic_ca[512];
	int error;

	/* Opens client pinned to primary test CA. */
	http = NULL;
	error = ol_http_open(ca_file, &http);
	CHECK(error == 0 && http != NULL);
	if (error != 0)
		return 1;

	/* 2a. Unknown CA -> fails with sent == 0. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-cl", unknown_port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error != 0 && reply.sent == 0 && reply.status == 0);
	ol_reply_clear(&reply);

	/* 2b. Expired certificate -> fails with sent == 0. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-cl", expired_port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error != 0 && reply.sent == 0 && reply.status == 0);
	ol_reply_clear(&reply);

	/* 2c. Wrong host SAN -> fails with sent == 0. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-cl", wrong_port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error != 0 && reply.sent == 0 && reply.status == 0);
	ol_reply_clear(&reply);

	/* 2d. TLS 1.1 server -> refused with sent == 0. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-cl", tls11_port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error != 0 && reply.sent == 0 && reply.status == 0);
	ol_reply_clear(&reply);

	ol_http_close(http);

	/* 2e. CA file mtime reload: replace other-ca with primary ca at the same path. */
	(void)snprintf(dynamic_ca, sizeof(dynamic_ca), "%s/reload-ca.pem", dir);
	error = copy_file_path(other_ca, dynamic_ca);
	CHECK(error == 0);
	reload_http = NULL;
	error = ol_http_open(dynamic_ca, &reload_http);
	CHECK(error == 0 && reload_http != NULL);
	if (error == 0) {
		ol_request_init(&req);
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-cl", good_port);
		req.method = "GET";
		req.url = url;
		error = ol_http_exchange(reload_http, &req, &reply);
		CHECK(error != 0 && reply.sent == 0);
		ol_reply_clear(&reply);

		/* Overwrites the same CA path with the valid CA and advances mtime. */
		error = copy_file_path(ca_file, dynamic_ca);
		CHECK(error == 0);
		times[0].tv_sec = time(NULL) + 5;
		times[0].tv_nsec = 0;
		times[1].tv_sec = time(NULL) + 5;
		times[1].tv_nsec = 0;
		(void)utimensat(AT_FDCWD, dynamic_ca, times, 0);

		ol_request_init(&req);
		req.method = "GET";
		req.url = url;
		error = ol_http_exchange(reload_http, &req, &reply);
		CHECK(error == 0 && reply.status == 200);
		ol_reply_clear(&reply);
		ol_http_close(reload_http);
	}

	return 0;
}

/* Suite 3: exact boundary and +1 over limits plus host allowlist and invalid request checks. */
static int
scenario_limits(
	const char *ca_file,
	unsigned port)
{
	static const char *const allow_hosts[] = {
		"graph.microsoft.com",
		".icloud.com",
		"127.0.0.1:4433",
		".1"
	};
	static const char *const banned[7] = {
		"Host", "Content-Length", "Connection", "Authorization",
		"Accept-Encoding", "Range", "If-Range"
	};
	struct ol_http *http;
	struct ol_request req;
	struct ol_reply reply;
	struct ol_header hdrs[33];
	char hdr_names[33][16];
	char url[256];
	char *big_url;
	char *big_val;
	size_t prefix_len;
	size_t pad_len;
	size_t i;
	int error;

	/* 3a. Exhaustive host allowlist tests including prefix attack rejection. */
	CHECK(ol_http_host_allowed("https://graph.microsoft.com/v1.0/me", allow_hosts, 4U) == 1);
	CHECK(ol_http_host_allowed("https://GRAPH.MICROSOFT.COM:443/v1", allow_hosts, 4U) == 1);
	CHECK(ol_http_host_allowed("https://graph.microsoft.com.evil.example/v1", allow_hosts, 4U) == 0);
	CHECK(ol_http_host_allowed("https://sub.graph.microsoft.com/v1", allow_hosts, 4U) == 0);
	CHECK(ol_http_host_allowed("https://graph.microsoft.com:8443/v1", allow_hosts, 4U) == 0);
	CHECK(ol_http_host_allowed("https://p01-caldav.icloud.com/1", allow_hosts, 4U) == 1);
	CHECK(ol_http_host_allowed("https://a.b.ICLOUD.COM/1", allow_hosts, 4U) == 1);
	CHECK(ol_http_host_allowed("https://icloud.com/1", allow_hosts, 4U) == 0);
	CHECK(ol_http_host_allowed("https://noticloud.com/1", allow_hosts, 4U) == 0);
	CHECK(ol_http_host_allowed("https://icloud.com.evil.example/1", allow_hosts, 4U) == 0);
	CHECK(ol_http_host_allowed("https://127.0.0.1:4433/api", allow_hosts, 4U) == 1);
	CHECK(ol_http_host_allowed("https://127.0.0.1:4434/api", allow_hosts, 4U) == 0);
	CHECK(ol_http_host_allowed("https://127.0.0.1/api", allow_hosts, 4U) == 0);
	CHECK(ol_http_host_allowed("http://graph.microsoft.com/v1", allow_hosts, 4U) == 0);

	http = NULL;
	error = ol_http_open(ca_file, &http);
	CHECK(error == 0 && http != NULL);
	if (error != 0)
		return 1;

	/* 3b. Request validation: auth off allowlist -> EINVAL, sent=0; bad URLs & headers -> EINVAL. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/echo", port);
	req.method = "GET";
	req.url = url;
	req.auth = OL_AUTH_BEARER;
	req.secret = "test-tok-1";
	req.hosts = allow_hosts;
	req.host_count = 4U;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EINVAL && reply.sent == 0);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	req.method = "HEAD";
	req.url = url;
	CHECK(ol_http_exchange(http, &req, &reply) == EINVAL && reply.sent == 0);

	ol_request_init(&req);
	req.method = "GET";
	req.url = "https://user:pass@127.0.0.1/a";
	CHECK(ol_http_exchange(http, &req, &reply) == EINVAL && reply.sent == 0);

	ol_request_init(&req);
	req.method = "GET";
	req.url = "https://127.0.0.1/a#frag";
	CHECK(ol_http_exchange(http, &req, &reply) == EINVAL && reply.sent == 0);

	ol_request_init(&req);
	req.method = "GET";
	req.url = "https://127.0.0.1/a b";
	CHECK(ol_http_exchange(http, &req, &reply) == EINVAL && reply.sent == 0);

	ol_request_init(&req);
	req.method = "GET";
	req.url = "https://127.0.0.1/\xc3\xa9";
	CHECK(ol_http_exchange(http, &req, &reply) == EINVAL && reply.sent == 0);

	/* Forbidden custom headers rejected with EINVAL. */
	for (i = 0U; i < 7U; i++) {
		hdrs[0].name = banned[i];
		hdrs[0].value = "x";
		ol_request_init(&req);
		req.method = "GET";
		req.url = url;
		req.headers = hdrs;
		req.header_count = 1U;
		CHECK(ol_http_exchange(http, &req, &reply) == EINVAL && reply.sent == 0);
	}

	/* 3c. URL exact 16 KiB passes; 16 KiB + 1 fails with EMSGSIZE and sent == 0. */
	big_url = malloc(OL_HTTP_URL_MAX + 32U);
	CHECK(big_url != NULL);
	if (big_url != NULL) {
		(void)snprintf(big_url, OL_HTTP_URL_MAX + 32U, "https://127.0.0.1:%u/url-ok?", port);
		prefix_len = strlen(big_url);
		pad_len = OL_HTTP_URL_MAX - prefix_len;
		memset(big_url + prefix_len, 'u', pad_len);
		big_url[OL_HTTP_URL_MAX] = '\0';

		ol_request_init(&req);
		req.method = "GET";
		req.url = big_url;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == 0 && reply.status == 200);
		ol_reply_clear(&reply);

		big_url[OL_HTTP_URL_MAX] = 'u';
		big_url[OL_HTTP_URL_MAX + 1U] = '\0';
		ol_request_init(&req);
		req.method = "GET";
		req.url = big_url;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == EMSGSIZE && reply.sent == 0);
		ol_reply_clear(&reply);
		free(big_url);
	}

	/* 3d. Request header count: 32 passes, 33 fails with EMSGSIZE; head > 64 KiB -> EMSGSIZE. */
	for (i = 0U; i < 33U; i++) {
		(void)snprintf(hdr_names[i], sizeof(hdr_names[i]), "X-K-%zu", i);
		hdrs[i].name = hdr_names[i];
		hdrs[i].value = "v";
	}
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/echo", port);
	req.method = "GET";
	req.url = url;
	req.headers = hdrs;
	req.header_count = 32U;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	req.method = "GET";
	req.url = url;
	req.headers = hdrs;
	req.header_count = 33U;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EMSGSIZE && reply.sent == 0);
	ol_reply_clear(&reply);

	big_val = malloc(OL_HTTP_REQ_HEAD_MAX + 16U);
	CHECK(big_val != NULL);
	if (big_val != NULL) {
		memset(big_val, 'a', OL_HTTP_REQ_HEAD_MAX);
		big_val[OL_HTTP_REQ_HEAD_MAX] = '\0';
		hdrs[0].name = "X-Big";
		hdrs[0].value = big_val;
		ol_request_init(&req);
		req.method = "GET";
		req.url = url;
		req.headers = hdrs;
		req.header_count = 1U;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == EMSGSIZE && reply.sent == 0);
		ol_reply_clear(&reply);
		free(big_val);
	}

	/* 3e. Response headers: exact 64 KiB passes, 64 KiB + 1 -> EMSGSIZE. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/hdr-64k-ok", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && strcmp(reply.body, "ok") == 0);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/hdr-64k-over", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EMSGSIZE && reply.sent == 1);
	ol_reply_clear(&reply);

	/* 3f. Response header line count: 100 passes, 101 -> EMSGSIZE. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/lines-100-ok", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/lines-101-over", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EMSGSIZE && reply.sent == 1 && reply.status == 200);
	ol_reply_clear(&reply);

	/* 3g. Response body default 1 MiB passes, 1 MiB + 1 -> EMSGSIZE. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/body-1m-ok", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && reply.length == OL_HTTP_BODY_DEFAULT);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/body-1m-over", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EMSGSIZE && reply.sent == 1 && reply.status == 200);
	ol_reply_clear(&reply);

	/* 3h. Chunked size overflow and chunked decoded body > limit -> EMSGSIZE. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/chunk-overflow", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EMSGSIZE && reply.sent == 1 && reply.status == 200);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/chunk-over-limit", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EMSGSIZE && reply.sent == 1 && reply.status == 200);
	ol_reply_clear(&reply);

	ol_http_close(http);
	return 0;
}

/* Suite 4: sent flag on refused connect, silent drop before reply and mid-body drop. */
static int
scenario_sent(
	const char *ca_file,
	unsigned port,
	unsigned closed_port)
{
	struct ol_http *http;
	struct ol_request req;
	struct ol_reply reply;
	char url[256];
	static const char *const places[5] = {
		"length", "chunk-line", "chunk-data", "chunk-crlf", "trailer"
	};
	static const char *const ends[2] = { "reset", "clean" };
	size_t where;
	size_t how;
	int error;

	http = NULL;
	error = ol_http_open(ca_file, &http);
	CHECK(error == 0 && http != NULL);
	if (error != 0)
		return 1;

	/* 4a. Unbound port: sent == 0, status == 0. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-cl", closed_port);
	req.method = "POST";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error != 0 && reply.sent == 0 && reply.status == 0);
	ol_reply_clear(&reply);

	/* 4b. Server reads request then closes without sending any reply byte: sent == 1, status == 0. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/drop-before-reply", port);
	req.method = "POST";
	req.url = url;
	req.body = "payload";
	req.body_length = 7U;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == ECONNRESET && reply.sent == 1 && reply.status == 0);
	ol_reply_clear(&reply);

	/* 4c. Server cuts mid-body after 200 OK: EPROTO, sent == 1, status == 200. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/trunc-body", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.sent == 1 && reply.status == 200 && reply.cut == 1);
	ol_reply_clear(&reply);

	/* 4d. Server cuts mid-body after 502: EPROTO, sent == 1, status == 502. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/trunc-body-502", port);
	req.method = "POST";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.sent == 1 && reply.status == 502 && reply.cut == 1);
	ol_reply_clear(&reply);

	/*
	 * 4e. Every place of a body where the connection can end, by a reset and
	 * by a clean close: the reply says that it was cut.
	 */
	for (where = 0U; where < 5U; where++) {
		for (how = 0U; how < 2U; how++) {
			ol_request_init(&req);
			(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/cut/%s/%s", port, places[where], ends[how]);
			req.method = "GET";
			req.url = url;
			error = ol_http_exchange(http, &req, &reply);
			CHECK(error == EPROTO && reply.sent == 1 && reply.status == 200 && reply.cut == 1);
			ol_reply_clear(&reply);
		}
	}

	/* 4f. A close-delimited body that ends without close_notify was cut. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/bad-unclean-eof", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.status == 200 && reply.cut == 1);
	ol_reply_clear(&reply);

	/* 4g. A whole reply and a malformed one were not cut. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-cl", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && reply.cut == 0);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/cl-and-chunked", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.cut == 0);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/chunk-overflow", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EMSGSIZE && reply.cut == 0);
	ol_reply_clear(&reply);

	ol_http_close(http);
	return 0;
}

/* Suite 5: 32 MiB file upload and download streaming, short body_file EIO, and plain-build RSS check. */
static int
scenario_stream32(
	const char *ca_file,
	const char *dir,
	unsigned port,
	int check_rss)
{
	struct ol_http *http;
	struct ol_request req;
	struct ol_reply reply;
	struct progress_state prog;
	struct rusage ru_before;
	struct rusage ru_after;
	unsigned char *verify_buf;
	char up_path[512];
	char down_path[512];
	char short_path[512];
	char url[256];
	unsigned blk;
	int up_fd;
	int down_fd;
	int short_fd;
	long rss_delta_kb;
	ssize_t rw;
	int error;

	/* Prepares the 32 MiB deterministic upload file on disk before measuring RSS. */
	(void)snprintf(up_path, sizeof(up_path), "%s/upload-32m.bin", dir);
	(void)snprintf(down_path, sizeof(down_path), "%s/download-32m.bin", dir);
	(void)snprintf(short_path, sizeof(short_path), "%s/short-file.bin", dir);
	up_fd = open(up_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	CHECK(up_fd >= 0);
	if (up_fd < 0)
		return 1;
	for (blk = 0U; blk < STREAM_BLOCKS; blk++) {
		rw = pwrite(up_fd,
			    pattern_2x + (blk % 251U),
			    STREAM_BLOCK_SIZE,
			    (off_t)((uint64_t)blk * (uint64_t)STREAM_BLOCK_SIZE));
		if (rw != (ssize_t)STREAM_BLOCK_SIZE) {
			CHECK(0);
			(void)close(up_fd);
			return 1;
		}
	}

	down_fd = open(down_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	CHECK(down_fd >= 0);
	if (down_fd < 0) {
		(void)close(up_fd);
		return 1;
	}

	http = NULL;
	error = ol_http_open(ca_file, &http);
	CHECK(error == 0 && http != NULL);
	if (error != 0) {
		(void)close(up_fd);
		(void)close(down_fd);
		return 1;
	}

	/* Samples baseline peak RSS after initial TLS library warm-up. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-204", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0);
	ol_reply_clear(&reply);
	memset(&ru_before, 0, sizeof(ru_before));
	(void)getrusage(RUSAGE_SELF, &ru_before);

	/* 5a. Streams 32 MiB file via PUT body_file and verifies stub byte match. */
	memset(&prog, 0, sizeof(prog));
	prog.monotonic_ok = 1;
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/upload-32m", port);
	req.method = "PUT";
	req.url = url;
	req.body_file = up_fd;
	req.body_offset = 0;
	req.body_file_length = (int64_t)STREAM_TOTAL_BYTES;
	req.progress = progress_cb;
	req.context = &prog;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && reply.body != NULL);
	if (reply.body != NULL) {
		CHECK(strstr(reply.body, "\"bytes\":33554432") != NULL);
		CHECK(strstr(reply.body, "\"match\":true") != NULL);
	}
	CHECK(prog.monotonic_ok == 1 && prog.last_done == STREAM_TOTAL_BYTES && prog.last_total == STREAM_TOTAL_BYTES);
	ol_reply_clear(&reply);

	/* 5b. Streams 32 MiB download straight into output fd via pwrite. */
	memset(&prog, 0, sizeof(prog));
	prog.monotonic_ok = 1;
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/download-32m", port);
	req.method = "GET";
	req.url = url;
	req.output = down_fd;
	req.output_offset = 0;
	req.output_max = STREAM_TOTAL_BYTES;
	req.progress = progress_cb;
	req.context = &prog;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && reply.body == NULL && reply.received == STREAM_TOTAL_BYTES);
	CHECK(prog.monotonic_ok == 1 && prog.last_done == STREAM_TOTAL_BYTES && prog.last_total == STREAM_TOTAL_BYTES);
	ol_reply_clear(&reply);

	/* Checks peak RSS growth in the plain (non-sanitizer) build. */
	memset(&ru_after, 0, sizeof(ru_after));
	(void)getrusage(RUSAGE_SELF, &ru_after);
	rss_delta_kb = ru_after.ru_maxrss - ru_before.ru_maxrss;
	if (check_rss != 0) {
		printf("rss32: maxrss_before=%ld KiB maxrss_after=%ld KiB delta=%ld KiB\n",
		       ru_before.ru_maxrss,
		       ru_after.ru_maxrss,
		       rss_delta_kb);
		CHECK(rss_delta_kb <= 24L * 1024L);
	}

	/* Verifies every single block of the downloaded 32 MiB file. */
	verify_buf = malloc(STREAM_BLOCK_SIZE);
	CHECK(verify_buf != NULL);
	if (verify_buf != NULL) {
		for (blk = 0U; blk < STREAM_BLOCKS; blk++) {
			rw = pread(down_fd,
				   verify_buf,
				   STREAM_BLOCK_SIZE,
				   (off_t)((uint64_t)blk * (uint64_t)STREAM_BLOCK_SIZE));
			if (rw != (ssize_t)STREAM_BLOCK_SIZE ||
			    memcmp(verify_buf, pattern_2x + (blk % 251U), STREAM_BLOCK_SIZE) != 0) {
				CHECK(0);
				break;
			}
		}
		free(verify_buf);
	}

	/* 5c. Short body_file after first 64 KiB -> closes connection, returns EIO with sent == 1. */
	short_fd = open(short_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	CHECK(short_fd >= 0);
	if (short_fd >= 0) {
		rw = pwrite(short_fd, pattern_2x, STREAM_BLOCK_SIZE, 0);
		CHECK(rw == (ssize_t)STREAM_BLOCK_SIZE);
		ol_request_init(&req);
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/upload-32m", port);
		req.method = "PUT";
		req.url = url;
		req.body_file = short_fd;
		req.body_offset = 0;
		req.body_file_length = (int64_t)(STREAM_BLOCK_SIZE * 2U);
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == EIO && reply.sent == 1);
		ol_reply_clear(&reply);
		(void)close(short_fd);
	}

	/* 5d. output_max smaller than Content-Length rejects with EMSGSIZE before writing any byte. */
	short_fd = -1;
	error = write_sentinel_file(short_path, (const unsigned char *)"KEEP", 4U, &short_fd);
	CHECK(error == 0);
	if (short_fd >= 0) {
		ol_request_init(&req);
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/download-32m", port);
		req.method = "GET";
		req.url = url;
		req.output = short_fd;
		req.output_offset = 0;
		req.output_max = 1024U;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == EMSGSIZE && reply.sent == 1 && reply.status == 200);
		CHECK(verify_file_exact(short_fd, (const unsigned char *)"KEEP", 4U) == 1);
		ol_reply_clear(&reply);
		(void)close(short_fd);
	}

	ol_http_close(http);
	(void)close(up_fd);
	(void)close(down_fd);
	return 0;
}

/* Suite 6: Range 206 matching start, wrong start -> EPROTO, 200 -> ESPIPE leaving file unchanged. */
static int
scenario_range(
	const char *ca_file,
	const char *dir,
	unsigned port)
{
	static const unsigned char sentinel[16] = "SENTINEL_16BYTES";
	static const unsigned char after_206[16] = "SE0123456789YTES";
	struct ol_http *http;
	struct ol_request req;
	struct ol_reply reply;
	char path[512];
	char url[256];
	int fd;
	int error;

	http = NULL;
	error = ol_http_open(ca_file, &http);
	CHECK(error == 0 && http != NULL);
	if (error != 0)
		return 1;

	/* 6a. Valid 206 Partial Content writes at output_offset and reports content_start/total. */
	(void)snprintf(path, sizeof(path), "%s/range-ok.bin", dir);
	fd = -1;
	error = write_sentinel_file(path, sentinel, sizeof(sentinel), &fd);
	CHECK(error == 0);
	if (fd >= 0) {
		ol_request_init(&req);
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/range-206", port);
		req.method = "GET";
		req.url = url;
		req.range_start = 10;
		req.range_end = 19;
		req.if_range = "\"r-etag\"";
		req.output = fd;
		req.output_offset = 2;
		req.output_max = 100U;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == 0 && reply.status == 206);
		CHECK(reply.content_start == 10 && reply.content_total == 100 && reply.received == 10U);
		CHECK(verify_file_exact(fd, after_206, sizeof(after_206)) == 1);
		ol_reply_clear(&reply);
		(void)close(fd);
	}

	/* 6b. 206 with mismatched Content-Range start -> EPROTO and file unchanged. */
	(void)snprintf(path, sizeof(path), "%s/range-wrong.bin", dir);
	fd = -1;
	error = write_sentinel_file(path, sentinel, sizeof(sentinel), &fd);
	CHECK(error == 0);
	if (fd >= 0) {
		ol_request_init(&req);
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/range-wrong-start", port);
		req.method = "GET";
		req.url = url;
		req.range_start = 10;
		req.range_end = 19;
		req.output = fd;
		req.output_offset = 0;
		req.output_max = 100U;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == EPROTO && reply.sent == 1 && reply.status == 206);
		CHECK(verify_file_exact(fd, sentinel, sizeof(sentinel)) == 1);
		ol_reply_clear(&reply);
		(void)close(fd);
	}

	/* 6c. 206 missing Content-Range -> EPROTO and file unchanged. */
	(void)snprintf(path, sizeof(path), "%s/range-nocr.bin", dir);
	fd = -1;
	error = write_sentinel_file(path, sentinel, sizeof(sentinel), &fd);
	CHECK(error == 0);
	if (fd >= 0) {
		ol_request_init(&req);
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/range-no-cr", port);
		req.method = "GET";
		req.url = url;
		req.range_start = 10;
		req.output = fd;
		req.output_offset = 0;
		req.output_max = 100U;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == EPROTO && reply.sent == 1 && reply.status == 206);
		CHECK(verify_file_exact(fd, sentinel, sizeof(sentinel)) == 1);
		ol_reply_clear(&reply);
		(void)close(fd);
	}

	/* 6d. Range request receiving 200 OK -> closes without reading body, returns ESPIPE, file unchanged. */
	(void)snprintf(path, sizeof(path), "%s/range-200.bin", dir);
	fd = -1;
	error = write_sentinel_file(path, sentinel, sizeof(sentinel), &fd);
	CHECK(error == 0);
	if (fd >= 0) {
		ol_request_init(&req);
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/range-200", port);
		req.method = "GET";
		req.url = url;
		req.range_start = 10;
		req.range_end = 19;
		req.output = fd;
		req.output_offset = 0;
		req.output_max = 100U;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == ESPIPE && reply.sent == 1 && reply.status == 200);
		CHECK(verify_file_exact(fd, sentinel, sizeof(sentinel)) == 1);
		ol_reply_clear(&reply);
		(void)close(fd);
	}

	ol_http_close(http);
	return 0;
}

/* Suite 7: redirects across hosts (Authorization stripped & never re-added), http:, loop, POST. */
static int
scenario_redirect(
	const char *ca_file,
	unsigned port)
{
	struct ol_http *http;
	struct ol_request req;
	struct ol_reply reply;
	char url[256];
	char host_pat[64];
	const char *hosts[1];
	int error;

	http = NULL;
	error = ol_http_open(ca_file, &http);
	CHECK(error == 0 && http != NULL);
	if (error != 0)
		return 1;
	(void)snprintf(host_pat, sizeof(host_pat), "127.0.0.1:%u", port);
	hosts[0] = host_pat;

	/* 7a. Redirect from 127.0.0.1 (in hosts) to localhost (not in hosts): stub sees NO Authorization. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/redir-cross", port);
	req.method = "GET";
	req.url = url;
	req.hosts = hosts;
	req.host_count = 1U;
	req.auth = OL_AUTH_BEARER;
	req.secret = "secret-cross-host";
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && reply.body != NULL);
	if (reply.body != NULL)
		CHECK(strstr(reply.body, "\"has_auth\":false") != NULL);
	ol_reply_clear(&reply);

	/* 7b. 127.0.0.1 -> localhost -> 127.0.0.1: Authorization stays stripped even after returning to allowlist. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/redir-back-1", port);
	req.method = "GET";
	req.url = url;
	req.hosts = hosts;
	req.host_count = 1U;
	req.auth = OL_AUTH_BEARER;
	req.secret = "secret-cross-host";
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200 && reply.body != NULL);
	if (reply.body != NULL)
		CHECK(strstr(reply.body, "\"has_auth\":false") != NULL);
	ol_reply_clear(&reply);

	/* 7c. Redirect to http:// fails with EPROTO. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/redir-http", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.sent == 1 && reply.status == 301);
	ol_reply_clear(&reply);

	/* 7d. Redirect loop fails with EPROTO after 5 hops. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/redir-loop", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == EPROTO && reply.sent == 1 && reply.status == 302 && reply.cut == 0);
	ol_reply_clear(&reply);

	/* 7e. Range and If-Range continue across GET redirects. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/redir-range", port);
	req.method = "GET";
	req.url = url;
	req.range_start = 10;
	req.range_end = 19;
	req.if_range = "\"r-etag\"";
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 206 && reply.content_start == 10 && reply.length == 10U);
	ol_reply_clear(&reply);

	/* 7g. A GET that asks to stay gets the redirect itself as its answer. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/redir-stay", port);
	req.method = "GET";
	req.url = url;
	req.stay = 1;
	req.hosts = hosts;
	req.host_count = 1U;
	req.auth = OL_AUTH_BEARER;
	req.secret = "secret-cross-host";
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 302 && reply.location != NULL && reply.cut == 0);
	if (reply.location != NULL)
		CHECK(strstr(reply.location, "/redir-stay-land") != NULL);
	ol_reply_clear(&reply);

	/* 7f. POST does not follow 302 redirect; returns 302 with Location populated. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/redir-post", port);
	req.method = "POST";
	req.url = url;
	req.body = "x";
	req.body_length = 1U;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 302 && reply.location != NULL);
	if (reply.location != NULL)
		CHECK(strstr(reply.location, "/echo") != NULL);
	ol_reply_clear(&reply);

	ol_http_close(http);
	return 0;
}

/* Suite 8: connection reuse (10 GETs = 1 conn), silent-close GET retry, POST no reuse & no retry. */
static int
scenario_pool(
	const char *ca_file,
	unsigned port)
{
	struct ol_http *http;
	struct ol_request req;
	struct ol_reply reply;
	char url[256];
	int first_conn;
	int conn_id;
	int post_hits;
	int dropped_gets;
	int i;
	int error;

	http = NULL;
	error = ol_http_open(ca_file, &http);
	CHECK(error == 0 && http != NULL);
	if (error != 0)
		return 1;

	/* Resets stub pool counters. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-reset", port);
	req.method = "POST";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0);
	ol_reply_clear(&reply);

	/* 8a. 10 consecutive GETs reuse the exact same TLS connection (1 conn_id). */
	first_conn = -1;
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-get", port);
	for (i = 0; i < 10; i++) {
		ol_request_init(&req);
		req.method = "GET";
		req.url = url;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == 0 && reply.status == 200);
		conn_id = -2;
		CHECK(extract_int_field(reply.body, "conn_id", &conn_id) == 0);
		if (i == 0)
			first_conn = conn_id;
		else
			CHECK(conn_id == first_conn);
		ol_reply_clear(&reply);
	}

	/* 8b. Stub silently closes idle connection after response -> next GET detects and succeeds. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-prime-idle-close", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200);
	ol_reply_clear(&reply);
	sleep_ms(30);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-get", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200);
	ol_reply_clear(&reply);

	/* 8c. Stub keeps socket open, reads next GET on pooled conn, then drops without reply -> GET retries once and succeeds. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-prime-drop-next", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200);
	first_conn = -1;
	CHECK(extract_int_field(reply.body, "conn_id", &first_conn) == 0);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-get", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200);
	conn_id = -1;
	CHECK(extract_int_field(reply.body, "conn_id", &conn_id) == 0);
	CHECK(conn_id != first_conn);
	ol_reply_clear(&reply);

	/* 8d. POST never reuses the pooled connection and never retries on silent drop (stub hits == 1, never 2). */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-prime-drop-next", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0);
	first_conn = -1;
	CHECK(extract_int_field(reply.body, "conn_id", &first_conn) == 0);
	ol_reply_clear(&reply);

	/* POST must open a fresh connection (not the primed pooled one) and fail on drop with hits == 1. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-post-drop", port);
	req.method = "POST";
	req.url = url;
	req.body = "once";
	req.body_length = 4U;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == ECONNRESET && reply.sent == 1 && reply.status == 0);
	ol_reply_clear(&reply);

	/* Also verify POST to /echo uses a distinct fresh connection even when a pooled GET conn exists. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-get", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0);
	first_conn = -1;
	CHECK(extract_int_field(reply.body, "conn_id", &first_conn) == 0);
	ol_reply_clear(&reply);

	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/echo", port);
	req.method = "POST";
	req.url = url;
	req.body = "fresh";
	req.body_length = 5U;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200);
	conn_id = -1;
	CHECK(extract_int_field(reply.body, "conn_id", &conn_id) == 0);
	CHECK(conn_id != first_conn);
	ol_reply_clear(&reply);

	/* Confirms stub saw dropped GET retry AND at most 1 POST drop hit (never 2). */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-stats", port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200);
	post_hits = -1;
	dropped_gets = -1;
	CHECK(extract_int_field(reply.body, "post_drop_hits", &post_hits) == 0);
	CHECK(extract_int_field(reply.body, "dropped_after_read", &dropped_gets) == 0);
	CHECK(post_hits == 1);
	CHECK(dropped_gets >= 1);
	ol_reply_clear(&reply);

	ol_http_close(http);
	return 0;
}

/* Helper running one cross-thread cancellation timing check (< 200 ms after cancel_set). */
static int
run_cancel_case(
	struct ol_http *http,
	const char *url,
	int wait_for_body,
	int delay_ms,
	int expect_sent,
	int expect_status)
{
	struct ol_request req;
	struct ol_reply reply;
	struct ol_cancel *cancel;
	struct cancel_job job;
	pthread_t tid;
	int64_t finished_at;
	int64_t react_ms;
	int error;

	cancel = NULL;
	error = ol_cancel_new(&cancel);
	CHECK(error == 0 && cancel != NULL);
	if (error != 0)
		return 1;
	CHECK(ol_cancel_is_set(cancel) == 0);

	memset(&job, 0, sizeof(job));
	job.cancel = cancel;
	job.delay_ms = delay_ms;
	job.wait_signal = wait_for_body;
	(void)pthread_mutex_init(&job.lock, NULL);
	(void)pthread_cond_init(&job.cond, NULL);
	error = pthread_create(&tid, NULL, cancel_thread_fn, &job);
	CHECK(error == 0);
	if (error != 0) {
		(void)pthread_cond_destroy(&job.cond);
		(void)pthread_mutex_destroy(&job.lock);
		ol_cancel_free(cancel);
		return 1;
	}

	ol_request_init(&req);
	req.method = "GET";
	req.url = url;
	req.cancel = cancel;
	if (wait_for_body != 0) {
		req.progress = cancel_on_progress;
		req.context = &job;
	}
	error = ol_http_exchange(http, &req, &reply);
	finished_at = ol_clock_ms();

	/* Unblocks helper if exchange aborted early before progress fired. */
	if (wait_for_body != 0) {
		(void)pthread_mutex_lock(&job.lock);
		job.ready = 1;
		(void)pthread_cond_signal(&job.cond);
		(void)pthread_mutex_unlock(&job.lock);
	}
	(void)pthread_join(tid, NULL);
	(void)pthread_cond_destroy(&job.cond);
	(void)pthread_mutex_destroy(&job.lock);

	react_ms = finished_at - job.triggered_at;
	CHECK(error == ECANCELED);
	CHECK(ol_cancel_is_set(cancel) == 1);
	CHECK(reply.sent == expect_sent);
	CHECK(reply.status == expect_status);
	CHECK(react_ms < 200);
	ol_reply_clear(&reply);
	ol_cancel_free(cancel);
	return 0;
}

/* Suite 9 (ASan+UBSan): cancellation during connect/handshake, header wait and mid-body. */
static int
scenario_cancel(
	const char *ca_file,
	unsigned main_port,
	unsigned stall_port)
{
	struct ol_http *http;
	struct ol_request req;
	struct ol_reply reply;
	struct ol_cancel *cancel;
	char url[256];
	int error;

	http = NULL;
	error = ol_http_open(ca_file, &http);
	CHECK(error == 0 && http != NULL);
	if (error != 0)
		return 1;

	/* 9a. Cancel during TLS connect/handshake -> ECANCELED, sent == 0. */
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/stall", stall_port);
	(void)run_cancel_case(http, url, 0, 40, 0, 0);

	/* Primes a keep-alive connection so header-wait cancel happens after send deterministically. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-204", main_port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0);
	ol_reply_clear(&reply);

	/* 9b. Cancel while waiting for response headers -> ECANCELED, sent == 1, status == 0. */
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/stall-headers", main_port);
	(void)run_cancel_case(http, url, 0, 60, 1, 0);

	/* 9c. Cancel mid-body triggered on first body bytes -> ECANCELED, sent == 1, status == 200. */
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/stall-body", main_port);
	(void)run_cancel_case(http, url, 1, 0, 1, 200);

	/* 9d. Pooled connection does not UAF a freed ol_cancel from an earlier request. */
	cancel = NULL;
	error = ol_cancel_new(&cancel);
	CHECK(error == 0);
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/pool-get", main_port);
	req.method = "GET";
	req.url = url;
	req.cancel = cancel;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200);
	ol_reply_clear(&reply);
	ol_cancel_free(cancel);

	ol_request_init(&req);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	CHECK(error == 0 && reply.status == 200);
	ol_reply_clear(&reply);

	ol_http_close(http);
	return 0;
}

/* Worker thread for TSan stress: exercises SSL_CTX cache and cross-thread cancellation. */
static void *
tsan_worker_fn(
	void *arg)
{
	struct tsan_worker_arg *worker;
	struct ol_http *http;
	struct ol_request req;
	struct ol_reply reply;
	struct ol_cancel *cancel;
	struct cancel_job job;
	pthread_t tid;
	char url[256];
	int64_t finished_at;
	int64_t react_ms;
	int wait_body;
	int error;

	worker = (struct tsan_worker_arg *)arg;
	http = NULL;
	error = ol_http_open(worker->ca_file, &http);
	if (error != 0 || http == NULL) {
		worker->failed = 1;
		return NULL;
	}

	/* Exercises concurrent SSL_CTX cache lookup and verified TLS exchange. */
	ol_request_init(&req);
	(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-cl", worker->main_port);
	req.method = "GET";
	req.url = url;
	error = ol_http_exchange(http, &req, &reply);
	if (error != 0 || reply.status != 200)
		worker->failed = 1;
	ol_reply_clear(&reply);

	/* Exercises cross-thread cancellation under TSan (connect / headers / body by id). */
	cancel = NULL;
	error = ol_cancel_new(&cancel);
	if (error != 0 || cancel == NULL) {
		worker->failed = 1;
		ol_http_close(http);
		return NULL;
	}
	wait_body = 0;
	if (worker->id % 3 == 2)
		wait_body = 1;
	memset(&job, 0, sizeof(job));
	job.cancel = cancel;
	job.delay_ms = 50;
	job.wait_signal = wait_body;
	(void)pthread_mutex_init(&job.lock, NULL);
	(void)pthread_cond_init(&job.cond, NULL);
	error = pthread_create(&tid, NULL, cancel_thread_fn, &job);
	if (error != 0) {
		worker->failed = 1;
		(void)pthread_cond_destroy(&job.cond);
		(void)pthread_mutex_destroy(&job.lock);
		ol_cancel_free(cancel);
		ol_http_close(http);
		return NULL;
	}

	ol_request_init(&req);
	if (worker->id % 3 == 0)
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/stall", worker->stall_port);
	else if (worker->id % 3 == 1)
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/stall-headers", worker->main_port);
	else
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/stall-body", worker->main_port);
	req.method = "GET";
	req.url = url;
	req.cancel = cancel;
	if (wait_body != 0) {
		req.progress = cancel_on_progress;
		req.context = &job;
	}
	error = ol_http_exchange(http, &req, &reply);
	finished_at = ol_clock_ms();
	if (wait_body != 0) {
		(void)pthread_mutex_lock(&job.lock);
		job.ready = 1;
		(void)pthread_cond_signal(&job.cond);
		(void)pthread_mutex_unlock(&job.lock);
	}
	(void)pthread_join(tid, NULL);
	(void)pthread_cond_destroy(&job.cond);
	(void)pthread_mutex_destroy(&job.lock);
	react_ms = finished_at - job.triggered_at;
	if (error != ECANCELED || react_ms >= 200)
		worker->failed = 1;
	ol_reply_clear(&reply);
	ol_cancel_free(cancel);
	ol_http_close(http);
	return NULL;
}

/* Suite 9 (TSan): single-thread warm-up of host OpenSSL CA cache, then full cancel + 3 parallel workers. */
static int
scenario_cancel_tsan(
	const char *ca_file,
	unsigned main_port,
	unsigned stall_port)
{
	struct ol_http *warmup;
	struct ol_request req;
	struct ol_reply reply;
	struct tsan_worker_arg args[3];
	pthread_t tids[3];
	char url[256];
	int i;
	int error;

	/*
	 * Completes one initial verification before parallel workers start so
	 * uninstrumented host libcrypto finishes its lazy X509 extension cache.
	 */
	warmup = NULL;
	error = ol_http_open(ca_file, &warmup);
	CHECK(error == 0 && warmup != NULL);
	if (error == 0) {
		ol_request_init(&req);
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/ok-204", main_port);
		req.method = "GET";
		req.url = url;
		error = ol_http_exchange(warmup, &req, &reply);
		CHECK(error == 0 && reply.status == 204);
		ol_reply_clear(&reply);
		ol_http_close(warmup);
	}

	/* Runs the full connect/headers/body/pooled-cancel suite under TSan. */
	(void)scenario_cancel(ca_file, main_port, stall_port);

	/* Spawns 3 concurrent workers exercising connect, header wait and mid-body cancel. */
	for (i = 0; i < 3; i++) {
		args[i].ca_file = ca_file;
		args[i].main_port = main_port;
		args[i].stall_port = stall_port;
		args[i].id = i;
		args[i].failed = 0;
		error = pthread_create(&tids[i], NULL, tsan_worker_fn, &args[i]);
		CHECK(error == 0);
	}
	for (i = 0; i < 3; i++) {
		(void)pthread_join(tids[i], NULL);
		CHECK(args[i].failed == 0);
	}

	return 0;
}

/* Suite 10: 404 (>64 KiB) and 500 error bodies stay in memory (<= 64 KiB) and never touch output file. */
static int
scenario_errbody(
	const char *ca_file,
	const char *dir,
	unsigned port)
{
	static const unsigned char sentinel[16] = "ORIGINAL_FILE_16";
	struct ol_http *http;
	struct ol_request req;
	struct ol_reply reply;
	char path[512];
	char url[256];
	int fd;
	int error;

	http = NULL;
	error = ol_http_open(ca_file, &http);
	CHECK(error == 0 && http != NULL);
	if (error != 0)
		return 1;

	/* 10a. 404 with 100 KiB body: capped at 64 KiB in reply.body, output file untouched. */
	(void)snprintf(path, sizeof(path), "%s/err-404.bin", dir);
	fd = -1;
	error = write_sentinel_file(path, sentinel, sizeof(sentinel), &fd);
	CHECK(error == 0);
	if (fd >= 0) {
		ol_request_init(&req);
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/err-404", port);
		req.method = "GET";
		req.url = url;
		req.output = fd;
		req.output_offset = 0;
		req.output_max = 1048576U;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == 0 && reply.status == 404 && reply.received == 0U);
		CHECK(reply.body != NULL && reply.length == OL_HTTP_ERROR_BODY_MAX);
		if (reply.body != NULL)
			CHECK(memcmp(reply.body, "E404-E404-", 10U) == 0);
		CHECK(verify_file_exact(fd, sentinel, sizeof(sentinel)) == 1);
		ol_reply_clear(&reply);
		(void)close(fd);
	}

	/* 10b. 500 with JSON body: stored in reply.body, output file untouched. */
	(void)snprintf(path, sizeof(path), "%s/err-500.bin", dir);
	fd = -1;
	error = write_sentinel_file(path, sentinel, sizeof(sentinel), &fd);
	CHECK(error == 0);
	if (fd >= 0) {
		ol_request_init(&req);
		(void)snprintf(url, sizeof(url), "https://127.0.0.1:%u/err-500", port);
		req.method = "GET";
		req.url = url;
		req.output = fd;
		req.output_offset = 0;
		req.output_max = 1048576U;
		error = ol_http_exchange(http, &req, &reply);
		CHECK(error == 0 && reply.status == 500 && reply.received == 0U);
		CHECK(reply.body != NULL && strstr(reply.body, "internal_failure") != NULL);
		CHECK(verify_file_exact(fd, sentinel, sizeof(sentinel)) == 1);
		ol_reply_clear(&reply);
		(void)close(fd);
	}

	ol_http_close(http);
	return 0;
}
