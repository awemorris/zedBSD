/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Deterministic malformed-reply tests for accountd's external response
 * parsers: HTTP framing (https.c), OAuth token and error JSON (oauth.c),
 * and Apple IMAP responses (apple.c).
 *
 * Compiled three times by tests/accountd-reply-host-test.sh with one of
 * TARGET_HTTPS, TARGET_OAUTH or TARGET_APPLE defined, so each target includes
 * its parser directly and invokes its static functions without symbol clashes.
 * Network I/O, TLS and the monotonic clock are replaced with in-memory fakes.
 */

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <syslog.h>
#include <time.h>

#ifdef TARGET_HTTPS
#include <crypto/err.h>
#include <crypto/x509.h>
#include <ssl/ssl.h>
#endif

/* Maximum mutated input buffer size (larger than header and body caps). */
#define REPLY_BUF_MAX		(320U * 1024U)

/* Fixed UTC timestamp used for deterministic IMF-fixdate checks (2026-12-29 08:10:00 GMT). */
#define REPLY_FIXED_EPOCH	1798531800L

/* Maximum fake I/O calls allowed in one round before reporting a stuck parser. */
#define REPLY_CALLS_MAX		500000U

/*
 * In-memory byte stream replacing TLS socket reads, writes and polling.
 *
 * One global instance is configured before each parser invocation so fake
 * SSL_read, SSL_write, SSL_get_error, SSL_pending and poll deliver bytes in
 * controlled piece sizes without touching the network.
 */
struct fake_stream {
	const unsigned char *data;
	size_t length;
	size_t pos;
	size_t piece_max;
	int clean_eof;
	int stall_at_end;
	int want_read_every;
	int want_read_armed;
	int want_write_once;
	int poll_step_ms;
	int last_error;
	unsigned read_calls;
	unsigned poll_calls;
};

/*
 * One seed input together with its expected result for unmutated checks.
 */
struct reply_seed {
	const char *name;
	const char *bytes;
	int expected_error;
	int expected_status;
	unsigned expected_retry;
	unsigned expected_result;
	int expected_forget;
	const char *expected_text;
	const char *expected_detail;
	uint32_t expected_expires;
};

/* Failure counter reported at exit. */
static unsigned failures;

/* Deterministic PRNG state (xorshift64). */
static uint64_t prng_state = 0x9e3779b97f4a7c15ULL;

#if defined(TARGET_HTTPS) || defined(TARGET_APPLE)
/* Synthetic monotonic clock in milliseconds, advanced only by fake_poll. */
static int64_t fake_now_ms = 1000000;

/* Active in-memory stream backing the TLS and poll fakes for the current round. */
static struct fake_stream active_stream;
#endif

static void check(int condition, int line, const char *text);
static uint64_t next_random(void);
static size_t next_range(size_t bound);
#if defined(TARGET_HTTPS) || defined(TARGET_APPLE)
static void stream_reset(const unsigned char *data, size_t length, size_t piece_max, int clean_eof, int stall_at_end, int want_read_every, int poll_step_ms);
static int fake_clock_gettime(clockid_t clock_id, struct timespec *ts);
static int fake_poll(struct pollfd *fds, nfds_t nfds, int timeout);
static int fake_SSL_read(void *ssl, void *buf, int num);
static int fake_SSL_write(void *ssl, const void *buf, int num);
static int fake_SSL_get_error(const void *ssl, int ret);
static int fake_SSL_pending(const void *ssl);
#endif
#if defined(TARGET_OAUTH) || defined(TARGET_APPLE)
static void fake_syslog(int priority, const char *format, ...);
#endif
static size_t mutate_bytes(unsigned char *out, size_t room, const unsigned char *seed_a, size_t len_a, const unsigned char *seed_b, size_t len_b);
static unsigned long parse_rounds(int argc, char **argv, unsigned long fallback);

#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

#ifdef TARGET_HTTPS
static time_t fake_time(time_t *out);
static void fake_ERR_clear_error(void);
#endif

/*
 * Replaces library I/O, clock and syslog calls inside the included parser
 * translation unit while leaving the test harness outside it untouched.
 */
#ifdef TARGET_HTTPS
#define SSL_read		fake_SSL_read
#define SSL_write		fake_SSL_write
#define SSL_get_error		fake_SSL_get_error
#define SSL_pending		fake_SSL_pending
#define ERR_clear_error		fake_ERR_clear_error
#define poll			fake_poll
#define clock_gettime		fake_clock_gettime
#define time			fake_time

#include "userland/desktop/accountd/https.c"

#undef SSL_read
#undef SSL_write
#undef SSL_get_error
#undef SSL_pending
#undef ERR_clear_error
#undef poll
#undef clock_gettime
#undef time
#endif

#ifdef TARGET_OAUTH
#define syslog			fake_syslog

#include "userland/desktop/accountd/oauth.c"

#undef syslog
#endif

#ifdef TARGET_APPLE
#define syslog			fake_syslog

#include "userland/desktop/accountd/apple.c"

#undef syslog
#endif

#ifdef TARGET_HTTPS
static int run_https_once(const unsigned char *bytes, size_t length, size_t piece_max, int clean_eof, int stall_at_end, int want_read_every, int poll_step_ms, struct ac_response *response, int64_t *elapsed_ms);
static void run_https_tests(unsigned long rounds);
#endif

#ifdef TARGET_OAUTH
static void run_oauth_tests(unsigned long rounds);
#endif

#ifdef TARGET_APPLE
static enum ac_imap_outcome run_apple_once(const unsigned char *bytes, size_t length, size_t piece_max, int clean_eof, int stall_at_end, int want_read_every, int poll_step_ms, int64_t *elapsed_ms);
static void run_apple_tests(unsigned long rounds);
#endif

/*
 * Wipes sensitive bytes in memory without needing libcrypto in every binary.
 */
void
pk_crypto_wipe(
	void *data,
	size_t length)
{
	/* Clears memory unconditionally when non-empty. */
	if (data != NULL && length > 0U)
		explicit_bzero(data, length);
}

#ifdef TARGET_OAUTH
/* Stub exchange so oauth.c links without network code; unit tests call grant/classify directly. */
int
ac_https_exchange(
	const struct ac_endpoint *to,
	const char *method,
	const char *path,
	const char *authorization,
	const char *form,
	size_t form_length,
	struct ac_response *response)
{
	(void)to;
	(void)method;
	(void)path;
	(void)authorization;
	(void)form;
	(void)form_length;
	(void)response;

	/* Reports unreachable when accidentally called in parser-only tests. */
	return EHOSTUNREACH;
}

/* Stub response cleanup matching https.h for oauth.c link completeness. */
void
ac_response_free(
	struct ac_response *response)
{
	/* Clears and frees any body buffer. */
	if (response == NULL)
		return;
	if (response->body != NULL) {
		pk_crypto_wipe(response->body, response->length + 1U);
		free(response->body);
	}
	pk_crypto_wipe(response, sizeof(*response));
}
#endif

#ifdef TARGET_APPLE
/* Minimal handle passed through ac_tls_* in the Apple IMAP target. */
struct ac_tls {
	int descriptor;
	void *ssl;
};

/* Returns the synthetic monotonic clock for Apple IMAP deadlines. */
int64_t
ac_clock_now_ms(
	void)
{
	struct timespec now;

	/* Reads the fake monotonic clock. */
	(void)fake_clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: monotonic milliseconds. */
	return (int64_t)now.tv_sec * 1000 + (int64_t)(now.tv_nsec / 1000000L);
}

/* Opens an in-memory TLS handle backed by active_stream. */
int
ac_tls_connect(
	const struct ac_endpoint *to,
	int64_t deadline_ms,
	struct ac_tls **out_tls)
{
	struct ac_tls *tls;

	(void)to;
	(void)deadline_ms;

	/* Allocates the lightweight handle for try_one_login. */
	tls = calloc(1U, sizeof(*tls));
	if (tls == NULL)
		return ENOMEM;
	tls->descriptor = 99;
	tls->ssl = &active_stream;

	/* Succeeded: handle ready. */
	*out_tls = tls;
	return 0;
}

/* Writes through fake_SSL_write and fake_poll until done or deadline_ms. */
int
ac_tls_write(
	struct ac_tls *tls,
	const void *bytes,
	size_t length,
	int64_t deadline_ms)
{
	struct pollfd watched;
	const unsigned char *cursor;
	size_t done;
	int64_t left;
	int chunk;
	int written;
	int reason;
	int ready;

	/* Loops through fake_SSL_write across WANT_WRITE retries. */
	cursor = (const unsigned char *)bytes;
	done = 0U;
	while (done < length) {
		chunk = 16384;
		if (length - done < (size_t)chunk)
			chunk = (int)(length - done);
		written = fake_SSL_write(tls->ssl, cursor + done, chunk);
		if (written > 0) {
			done += (size_t)written;
			continue;
		}
		reason = fake_SSL_get_error(tls->ssl, written);
		if (reason == 2 || reason == 3) {
			left = deadline_ms - ac_clock_now_ms();
			if (left <= 0)
				return ETIMEDOUT;
			watched.fd = tls->descriptor;
			watched.events = POLLOUT;
			watched.revents = 0;
			ready = fake_poll(&watched, 1, (int)left);
			if (ready == 0)
				return ETIMEDOUT;
			continue;
		}
		return ECONNRESET;
	}

	/* Succeeded: all bytes written. */
	return 0;
}

/* Reads through fake_SSL_read, fake_SSL_pending and fake_poll until data, clean EOF or deadline_ms. */
int
ac_tls_read(
	struct ac_tls *tls,
	void *bytes,
	size_t room,
	int64_t deadline_ms,
	size_t *got,
	int *clean_eof)
{
	struct pollfd watched;
	int64_t left;
	int chunk;
	int result;
	int reason;
	int ready;

	/* Drives fake_SSL_read with the same WANT_READ / ZERO_RETURN contract as https.c. */
	*got = 0U;
	*clean_eof = 0;
	chunk = INT_MAX;
	if (room < (size_t)chunk)
		chunk = (int)room;
	for (;;) {
		(void)fake_SSL_pending(tls->ssl);
		result = fake_SSL_read(tls->ssl, bytes, chunk);
		if (result > 0) {
			*got = (size_t)result;
			return 0;
		}
		reason = fake_SSL_get_error(tls->ssl, result);
		if (reason == 6) {
			*clean_eof = 1;
			return 0;
		}
		if (reason == 2 || reason == 3) {
			left = deadline_ms - ac_clock_now_ms();
			if (left <= 0)
				return ETIMEDOUT;
			watched.fd = tls->descriptor;
			watched.events = POLLIN;
			watched.revents = 0;
			ready = fake_poll(&watched, 1, (int)left);
			if (ready == 0)
				return ETIMEDOUT;
			continue;
		}
		return ECONNRESET;
	}
}

/* Releases the in-memory TLS handle. */
void
ac_tls_close(
	struct ac_tls *tls)
{
	/* Frees the handle allocated by ac_tls_connect. */
	free(tls);
}
#endif

/*
 * Runs the selected target's clean seeds and malformed-reply fuzz rounds.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned long rounds;
	const char *label;

	/* Selects round count from argv[1] or defaults to 80000 per target (240000 total). */
	rounds = parse_rounds(argc, argv, 80000UL);
	label = "unknown";

#ifdef TARGET_HTTPS
	label = "https";
	run_https_tests(rounds);
#endif

#ifdef TARGET_OAUTH
	label = "oauth";
	run_oauth_tests(rounds);
#endif

#ifdef TARGET_APPLE
	label = "apple";
	run_apple_tests(rounds);
#endif

	/* Prints summary and exits non-zero on any failure. */
	printf("%s: %lu rounds, %u failures\n", label, rounds, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: all seeds and mutated rounds passed. */
	return 0;
}

/* Records a failed assertion with source line and text. */
static void
check(
	int condition,
	int line,
	const char *text)
{
	/* Reports the first 32 failures in detail so logs stay readable. */
	if (condition != 0)
		return;
	if (failures < 32U)
		printf("line %d: %s\n", line, text);
	failures++;
}

/* Produces the next pseudo-random 64-bit value (xorshift64). */
static uint64_t
next_random(
	void)
{
	/* Updates the fixed-seed generator state. */
	prng_state ^= prng_state << 13;
	prng_state ^= prng_state >> 7;
	prng_state ^= prng_state << 17;

	/* Succeeded: next random word. */
	return prng_state;
}

/* Returns a pseudo-random index in [0, bound), or 0 when bound is 0. */
static size_t
next_range(
	size_t bound)
{
	/* Avoids modulo by zero. */
	if (bound == 0U)
		return 0U;

	/* Succeeded: bounded index. */
	return (size_t)(next_random() % (uint64_t)bound);
}

#if defined(TARGET_HTTPS) || defined(TARGET_APPLE)
/* Resets the in-memory stream and synthetic clock for one parser round. */
static void
stream_reset(
	const unsigned char *data,
	size_t length,
	size_t piece_max,
	int clean_eof,
	int stall_at_end,
	int want_read_every,
	int poll_step_ms)
{
	/* Initializes every field explicitly so no state leaks across rounds. */
	memset(&active_stream, 0, sizeof(active_stream));
	active_stream.data = data;
	active_stream.length = length;
	active_stream.pos = 0U;
	active_stream.piece_max = piece_max;
	if (active_stream.piece_max == 0U)
		active_stream.piece_max = 1U;
	active_stream.clean_eof = clean_eof;
	active_stream.stall_at_end = stall_at_end;
	active_stream.want_read_every = want_read_every;
	active_stream.want_read_armed = want_read_every > 0 ? 1 : 0;
	active_stream.want_write_once = want_read_every > 0 ? 1 : 0;
	active_stream.poll_step_ms = poll_step_ms;
	if (active_stream.poll_step_ms <= 0)
		active_stream.poll_step_ms = 1;
	active_stream.last_error = 0;
	fake_now_ms = 1000000;
}

/* Supplies the synthetic monotonic clock to the parser under test. */
static int
fake_clock_gettime(
	clockid_t clock_id,
	struct timespec *ts)
{
	(void)clock_id;

	/* Converts fake_now_ms to seconds and nanoseconds. */
	ts->tv_sec = (time_t)(fake_now_ms / 1000);
	ts->tv_nsec = (long)((fake_now_ms % 1000) * 1000000L);

	/* Succeeded: synthetic clock read. */
	return 0;
}

/* Advances the synthetic clock and reports socket readiness or timeout. */
static int
fake_poll(
	struct pollfd *fds,
	nfds_t nfds,
	int timeout)
{
	int step;

	/* Counts poll invocations to guard against non-terminating loops. */
	active_stream.poll_calls++;
	if (active_stream.poll_calls > REPLY_CALLS_MAX)
		return 0;

	/* Advances synthetic time without overshooting a finite timeout. */
	step = active_stream.poll_step_ms;
	if (timeout >= 0 && step >= timeout) {
		fake_now_ms += timeout;
		return 0;
	}
	fake_now_ms += step;

	/* Marks the polled descriptor ready. */
	if (fds != NULL && nfds > 0U)
		fds[0].revents = fds[0].events;

	/* Succeeded: descriptor became ready. */
	return 1;
}

/* Delivers bounded byte slices from active_stream, simulating WANT_READ and EOF. */
static int
fake_SSL_read(
	void *ssl,
	void *buf,
	int num)
{
	struct fake_stream *stream;
	size_t avail;
	size_t take;

	/* Uses active_stream when ssl points to it. */
	stream = (struct fake_stream *)ssl;
	if (stream == NULL)
		stream = &active_stream;
	stream->read_calls++;
	if (stream->read_calls > REPLY_CALLS_MAX) {
		stream->last_error = 5;
		return -1;
	}

	/* Injects periodic WANT_READ to exercise poll and deadline accounting. */
	if (stream->want_read_every > 0 &&
	    stream->want_read_armed != 0 &&
	    (stream->read_calls % (unsigned)stream->want_read_every) == 0U) {
		stream->want_read_armed = 0;
		stream->last_error = 2;
		return -1;
	}
	stream->want_read_armed = 1;

	/* Handles end of stream: stall until timeout, clean TLS close, or abrupt reset. */
	if (stream->pos >= stream->length) {
		if (stream->stall_at_end != 0) {
			stream->last_error = 2;
			return -1;
		}
		if (stream->clean_eof != 0) {
			stream->last_error = 6;
			return 0;
		}
		stream->last_error = 5;
		errno = ECONNRESET;
		return -1;
	}

	/* Copies at most piece_max bytes into the caller's buffer. */
	avail = stream->length - stream->pos;
	take = avail;
	if (num > 0 && (size_t)num < take)
		take = (size_t)num;
	if (stream->piece_max < take)
		take = stream->piece_max;
	if (take > (size_t)INT_MAX)
		take = (size_t)INT_MAX;
	memcpy(buf, stream->data + stream->pos, take);
	stream->pos += take;
	stream->last_error = 0;

	/* Succeeded: byte count delivered. */
	return (int)take;
}

/* Accepts outgoing request bytes with optional WANT_WRITE retry. */
static int
fake_SSL_write(
	void *ssl,
	const void *buf,
	int num)
{
	struct fake_stream *stream;
	int take;

	(void)buf;

	/* Simulates one WANT_WRITE before accepting bytes in piece_max slices. */
	stream = (struct fake_stream *)ssl;
	if (stream == NULL)
		stream = &active_stream;
	if (stream->want_write_once > 0) {
		stream->want_write_once--;
		stream->last_error = 3;
		return -1;
	}
	take = num;
	if (stream->piece_max > 0U && stream->piece_max < (size_t)take)
		take = (int)stream->piece_max;
	if (take < 1 && num > 0)
		take = 1;
	stream->last_error = 0;

	/* Succeeded: bytes accepted. */
	return take;
}

/* Reports the OpenSSL error code recorded by the last fake SSL call. */
static int
fake_SSL_get_error(
	const void *ssl,
	int ret)
{
	const struct fake_stream *stream;

	(void)ret;

	/* Returns the recorded SSL_ERROR_* value (2 WANT_READ, 3 WANT_WRITE, 5 SYSCALL, 6 ZERO_RETURN). */
	stream = (const struct fake_stream *)ssl;
	if (stream == NULL)
		stream = &active_stream;
	return stream->last_error;
}

/* Reports how many unread bytes remain in active_stream. */
static int
fake_SSL_pending(
	const void *ssl)
{
	const struct fake_stream *stream;
	size_t left;

	/* Clamps remaining bytes to INT_MAX. */
	stream = (const struct fake_stream *)ssl;
	if (stream == NULL)
		stream = &active_stream;
	if (stream->pos >= stream->length)
		return 0;
	left = stream->length - stream->pos;
	if (left > (size_t)INT_MAX)
		left = (size_t)INT_MAX;

	/* Succeeded: buffered bytes left. */
	return (int)left;
}
#endif

#if defined(TARGET_OAUTH) || defined(TARGET_APPLE)
/* Suppresses syslog traffic during high-volume parser fuzzing. */
static void
fake_syslog(
	int priority,
	const char *format,
	...)
{
	(void)priority;
	(void)format;
}
#endif

#ifdef TARGET_HTTPS
/* Returns a fixed calendar epoch so IMF-fixdate Retry-After checks are repeatable. */
static time_t
fake_time(
	time_t *out)
{
	/* Stores the fixed timestamp when requested. */
	if (out != NULL)
		*out = (time_t)REPLY_FIXED_EPOCH;

	/* Succeeded: fixed UTC epoch. */
	return (time_t)REPLY_FIXED_EPOCH;
}

/* No-op replacement for ERR_clear_error in the in-memory HTTPS test harness. */
static void
fake_ERR_clear_error(
	void)
{
}
#endif

/*
 * Builds one mutated byte buffer from seed_a (and optionally seed_b):
 * flips bytes, deletes slices, inserts bytes/tokens, repeats slices,
 * truncates, concatenates two seeds, and inflates numeric length fields.
 */
static size_t
mutate_bytes(
	unsigned char *out,
	size_t room,
	const unsigned char *seed_a,
	size_t len_a,
	const unsigned char *seed_b,
	size_t len_b)
{
	static const char *const big_numbers[] = {
		"99999999999999999999",
		"18446744073709551615",
		"2147483648",
		"262145",
		"ffffffffffffffff",
		"-1",
		"0"
	};
	static const char *const tokens[] = {
		"\r\n\r\n",
		"\r\n",
		"\n",
		"\r",
		"Content-Length: 99999999\r\n",
		"Transfer-Encoding: chunked\r\n",
		"\"access_token\":\"x\"",
		"AADSTS99999999999999999",
		"{99999999}\r\n",
		"\\uD800\\uDC00",
		"\\u0000"
	};
	static const unsigned char edge[] = { 0x00, '\r', '\n', '"', '\\', '{', '}', ';', ':', ' ', 0x7f, 0x80, 0xff };
	size_t len;
	size_t pos;
	size_t idx;
	size_t span;
	size_t add;
	size_t reps;
	size_t steps;
	size_t step;
	size_t i;
	size_t op;
	const char *pick;
	size_t pick_len;

	/* Starts from seed_a, or the concatenation of seed_a and seed_b. */
	len = len_a;
	if (len > room)
		len = room;
	memcpy(out, seed_a, len);
	if (next_range(6U) == 0U && len_b > 0U && len < room) {
		add = len_b;
		if (add > room - len)
			add = room - len;
		memcpy(out + len, seed_b, add);
		len += add;
	}

	/* Applies 1 to 3 random mutations in sequence. */
	steps = 1U + next_range(3U);
	for (step = 0U; step < steps; step++) {
		op = next_range(7U);
		if (op == 0U && len > 0U) {
			/* Replaces 1..8 random bytes, biasing toward boundary characters. */
			add = 1U + next_range(8U);
			for (i = 0U; i < add; i++) {
				pos = next_range(len);
				if (next_range(3U) == 0U) {
					out[pos] = edge[next_range(sizeof(edge))];
				} else {
					out[pos] = (unsigned char)next_random();
				}
			}
		} else if (op == 1U && len > 1U) {
			/* Deletes a random slice. */
			pos = next_range(len);
			span = 1U + next_range(32U);
			if (span > len - pos)
				span = len - pos;
			memmove(out + pos, out + pos + span, len - pos - span);
			len -= span;
		} else if (op == 2U && len < room) {
			/* Inserts either a protocol token or random bytes. */
			pos = next_range(len + 1U);
			if (next_range(2U) == 0U) {
				pick = tokens[next_range(sizeof(tokens) / sizeof(tokens[0]))];
				pick_len = strlen(pick);
				if (pick_len <= room - len) {
					memmove(out + pos + pick_len, out + pos, len - pos);
					memcpy(out + pos, pick, pick_len);
					len += pick_len;
				}
			} else {
				add = 1U + next_range(24U);
				if (add > room - len)
					add = room - len;
				memmove(out + pos + add, out + pos, len - pos);
				for (i = 0U; i < add; i++)
					out[pos + i] = (unsigned char)next_random();
				len += add;
			}
		} else if (op == 3U && len > 0U && len < room) {
			/* Repeats a random slice, occasionally large enough to cross buffer caps. */
			pos = next_range(len);
			span = 1U + next_range(64U);
			if (span > len - pos)
				span = len - pos;
			reps = 1U + next_range(12U);
			if (next_range(64U) == 0U)
				reps = 600U;
			for (i = 0U; i < reps && span <= room - len; i++) {
				memcpy(out + len, out + pos, span);
				len += span;
			}
		} else if (op == 4U && len > 0U) {
			/* Truncates at a random boundary. */
			len = next_range(len);
		} else if (op == 5U && len > 0U) {
			/* Replaces a digit run with an oversized or edge numeric value. */
			pos = next_range(len);
			for (i = 0U; i < len; i++) {
				idx = (pos + i) % len;

				if ((out[idx] >= '0' && out[idx] <= '9') ||
				    (out[idx] >= 'a' && out[idx] <= 'f')) {
					span = 1U;
					while (idx + span < len &&
					       ((out[idx + span] >= '0' && out[idx + span] <= '9') ||
						(out[idx + span] >= 'a' && out[idx + span] <= 'f')))
						span++;
					pick = big_numbers[next_range(sizeof(big_numbers) / sizeof(big_numbers[0]))];
					pick_len = strlen(pick);
					if (len - span + pick_len <= room) {
						memmove(out + idx + pick_len, out + idx + span, len - idx - span);
						memcpy(out + idx, pick, pick_len);
						len = len - span + pick_len;
					}
					break;
				}
			}
		} else if (len > 0U && len < room) {
			/* Prepends or appends a short random suffix/prefix. */
			add = 1U + next_range(16U);
			if (add > room - len)
				add = room - len;
			for (i = 0U; i < add; i++)
				out[len + i] = (unsigned char)next_random();
			len += add;
		}
	}

	/* Succeeded: mutated byte count. */
	return len;
}

/* Parses an optional round count argument from argv[1], falling back to fallback. */
static unsigned long
parse_rounds(
	int argc,
	char **argv,
	unsigned long fallback)
{
	char *end;
	unsigned long value;

	/* Uses fallback when no argument was given. */
	if (argc < 2 || argv[1] == NULL || argv[1][0] == '\0')
		return fallback;
	end = NULL;
	value = strtoul(argv[1], &end, 10);
	if (end == argv[1] || *end != '\0' || value == 0UL)
		return fallback;

	/* Succeeded: requested round count. */
	return value;
}

#ifdef TARGET_HTTPS
/* Feeds one HTTP response byte stream through https.c's write, header and body parsers. */
static int
run_https_once(
	const unsigned char *bytes,
	size_t length,
	size_t piece_max,
	int clean_eof,
	int stall_at_end,
	int want_read_every,
	int poll_step_ms,
	struct ac_response *response,
	int64_t *elapsed_ms)
{
	struct ac_tls tls;
	struct ac_tls_reader reader;
	struct ac_http_meta meta;
	unsigned char *header_buffer;
	size_t header_end;
	size_t total_read;
	size_t extra_length;
	int64_t start_ms;
	int64_t deadline;
	int eof;
	int error;

	/* Resets output, synthetic stream and 30-second deadline. */
	memset(response, 0, sizeof(*response));
	stream_reset(bytes, length, piece_max, clean_eof, stall_at_end, want_read_every, poll_step_ms);
	start_ms = ac_clock_now_ms();
	deadline = start_ms + AC_HTTPS_TOTAL_MS;

	/* Builds an in-memory ac_tls handle without opening any socket. */
	memset(&tls, 0, sizeof(tls));
	tls.descriptor = 99;
	tls.ssl = (SSL *)&active_stream;

	/* Exercises the non-blocking TLS write path and pending query with a synthetic request. */
	(void)fake_SSL_pending(&active_stream);
	error = ac_tls_write(&tls, "POST /token HTTP/1.1\r\nHost: example\r\n\r\n", 39U, deadline);
	if (error != 0) {
		*elapsed_ms = ac_clock_now_ms() - start_ms;
		return error;
	}

	/* Reads and parses the response header block. */
	header_buffer = malloc(AC_HTTPS_HEADER_MAX);
	if (header_buffer == NULL) {
		*elapsed_ms = ac_clock_now_ms() - start_ms;
		return ENOMEM;
	}
	header_end = 0U;
	total_read = 0U;
	eof = 0;
	error = read_header_block(&tls, deadline, header_buffer, &header_end, &total_read, &eof);
	if (error == 0)
		error = parse_headers(header_buffer, header_end, &meta);

	/* Streams the body according to the parsed framing metadata. */
	if (error == 0) {
		memset(&reader, 0, sizeof(reader));
		reader.tls = &tls;
		reader.deadline = deadline;
		reader.clean_eof = eof;
		extra_length = total_read - header_end;
		if (extra_length > 0U) {
			if (extra_length > sizeof(reader.buffer))
				extra_length = sizeof(reader.buffer);
			memcpy(reader.buffer, header_buffer + header_end, extra_length);
			reader.available = extra_length;
		}
		if (meta.status == 204 || meta.status == 304) {
			response->body = calloc(1U, 1U);
			if (response->body == NULL)
				error = ENOMEM;
			else
				response->length = 0U;
		} else if (meta.chunked != 0) {
			error = read_body_chunked(&reader, &response->body, &response->length);
		} else if (meta.has_length != 0) {
			error = read_body_length(&reader, meta.content_length, &response->body, &response->length);
		} else {
			error = read_body_eof(&reader, &response->body, &response->length);
		}
		pk_crypto_wipe(reader.buffer, sizeof(reader.buffer));
	}

	/* Publishes metadata and frees the temporary header buffer. */
	pk_crypto_wipe(header_buffer, AC_HTTPS_HEADER_MAX);
	free(header_buffer);
	*elapsed_ms = ac_clock_now_ms() - start_ms;
	if (error != 0) {
		ac_response_free(response);
		return error;
	}
	response->status = meta.status;
	response->retry_after = meta.retry_after;
	memcpy(response->type, meta.type, sizeof(response->type));

	/* Succeeded: response decoded. */
	return 0;
}

/* Verifies clean HTTPS seeds and runs mutated HTTP framing rounds. */
static void
run_https_tests(
	unsigned long rounds)
{
	static const struct reply_seed seeds[] = {
		{
			"cl-200",
			"HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\nContent-Length: 45\r\n\r\n{\"access_token\":\"tok1\",\"token_type\":\"Bearer\"}",
			0, 200, 0U, 0U, 0, "{\"access_token\":\"tok1\",\"token_type\":\"Bearer\"}", "application/json", 0U
		},
		{
			"chunked-200",
			"HTTP/1.1 200 OK\r\nContent-Type: APPLICATION/JSON\r\nTransfer-Encoding: chunked\r\n\r\n14\r\n{\"access_token\":\"a\",\r\n16;ext=1\r\n\"token_type\":\"bearer\"}\r\n0\r\nX-Trailer: ok\r\n\r\n",
			0, 200, 0U, 0U, 0, "{\"access_token\":\"a\",\"token_type\":\"bearer\"}", "application/json", 0U
		},
		{
			"eof-http10",
			"HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n\r\n{\"access_token\":\"eof-tok\",\"token_type\":\"bearer\",\"expires_in\":1200}",
			0, 200, 0U, 0U, 0, "{\"access_token\":\"eof-tok\",\"token_type\":\"bearer\",\"expires_in\":1200}", "application/json", 0U
		},
		{
			"cl-429-retry",
			"HTTP/1.1 429 Too Many Requests\r\nRetry-After: 120\r\nContent-Type: application/json\r\nContent-Length: 35\r\n\r\n{\"error\":\"temporarily_unavailable\"}",
			0, 429, 120U, 0U, 0, "{\"error\":\"temporarily_unavailable\"}", "application/json", 0U
		},
		{
			"chunked-503-date",
			"HTTP/1.1 503 Service Unavailable\r\nRetry-After: Tue, 29 Dec 2026 08:15:00 GMT\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
			0, 503, 300U, 0U, 0, "", "", 0U
		},
		{
			"no-content-204",
			"HTTP/1.1 204 No Content\r\nContent-Type: text/plain\r\n\r\n",
			0, 204, 0U, 0U, 0, "", "text/plain", 0U
		},
		{
			"cl-400",
			"HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\nContent-Length: 25\r\n\r\n{\"error\":\"invalid_grant\"}",
			0, 400, 0U, 0U, 0, "{\"error\":\"invalid_grant\"}", "application/json", 0U
		}
	};
	static const size_t piece_table[] = { 1U, 2U, 3U, 7U, 19U, 64U, 512U, 4096U, 65536U };
	const struct reply_seed *a;
	const struct reply_seed *b;
	struct ac_response response;
	unsigned char *buffer;
	int64_t elapsed_ms;
	size_t seed_count;
	size_t seed_len;
	size_t len;
	size_t piece;
	size_t i;
	size_t j;
	unsigned long round;
	int clean_eof;
	int stall;
	int want_every;
	int step_ms;
	int error;

	/* Verifies every unmutated seed across 1-byte, small and full-buffer pieces. */
	seed_count = sizeof(seeds) / sizeof(seeds[0]);
	for (i = 0U; i < seed_count; i++) {
		seed_len = strlen(seeds[i].bytes);
		for (j = 0U; j < 3U; j++) {
			piece = 1U;
			if (j == 1U)
				piece = 13U;
			else if (j == 2U)
				piece = seed_len;
			error = run_https_once((const unsigned char *)seeds[i].bytes,
					       seed_len,
					       piece,
					       1,
					       0,
					       j == 0U ? 5 : 0,
					       10,
					       &response,
					       &elapsed_ms);
			CHECK(error == seeds[i].expected_error);
			CHECK(elapsed_ms >= 0 && elapsed_ms <= AC_HTTPS_TOTAL_MS);
			if (error == 0) {
				CHECK(response.status == seeds[i].expected_status);
				CHECK(response.retry_after == seeds[i].expected_retry);
				CHECK(strcmp(response.type, seeds[i].expected_detail) == 0);
				CHECK(response.length == strlen(seeds[i].expected_text));
				CHECK(response.length <= AC_HTTPS_BODY_MAX);
				CHECK(response.body != NULL && strcmp(response.body, seeds[i].expected_text) == 0);
				ac_response_free(&response);
			}
		}
	}

	/* Verifies stalled stream stops at the 30-second fake clock limit and oversized bodies fail with EMSGSIZE. */
	error = run_https_once((const unsigned char *)"HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc",
			       42U,
			       7U,
			       0,
			       1,
			       0,
			       1000,
			       &response,
			       &elapsed_ms);
	CHECK(error == ETIMEDOUT);
	CHECK(elapsed_ms == AC_HTTPS_TOTAL_MS);
	error = run_https_once((const unsigned char *)"HTTP/1.1 200 OK\r\nContent-Length: 262145\r\n\r\n",
			       43U,
			       43U,
			       1,
			       0,
			       0,
			       10,
			       &response,
			       &elapsed_ms);
	CHECK(error == EMSGSIZE);
	CHECK(elapsed_ms <= AC_HTTPS_TOTAL_MS);

	/* Allocates one reusable mutation buffer for all fuzz rounds. */
	buffer = malloc(REPLY_BUF_MAX);
	CHECK(buffer != NULL);
	if (buffer == NULL)
		return;

	/* Runs deterministic mutated HTTP responses with varying chunking and fake clock steps. */
	for (round = 0UL; round < rounds; round++) {
		a = &seeds[next_range(seed_count)];
		b = &seeds[next_range(seed_count)];
		len = mutate_bytes(buffer,
				   REPLY_BUF_MAX,
				   (const unsigned char *)a->bytes,
				   strlen(a->bytes),
				   (const unsigned char *)b->bytes,
				   strlen(b->bytes));
		piece = piece_table[next_range(sizeof(piece_table) / sizeof(piece_table[0]))];
		clean_eof = (int)next_range(2U);
		stall = (next_range(32U) == 0U) ? 1 : 0;
		want_every = (next_range(8U) == 0U) ? (int)(1U + next_range(7U)) : 0;
		step_ms = stall != 0 ? 5000 : (int)(1U + next_range(200U));

		error = run_https_once(buffer, len, piece, clean_eof, stall, want_every, step_ms, &response, &elapsed_ms);
		CHECK(elapsed_ms >= 0 && elapsed_ms <= AC_HTTPS_TOTAL_MS);
		CHECK(active_stream.read_calls <= REPLY_CALLS_MAX);
		CHECK(active_stream.poll_calls <= REPLY_CALLS_MAX);
		if (error == 0) {
			CHECK(response.body != NULL);
			CHECK(response.length <= AC_HTTPS_BODY_MAX);
			if (response.body != NULL)
				CHECK(response.body[response.length] == '\0');
			ac_response_free(&response);
		}
	}

	free(buffer);
}
#endif

#ifdef TARGET_OAUTH
/* Verifies clean token/error JSON seeds and runs mutated OAuth JSON rounds. */
static void
run_oauth_tests(
	unsigned long rounds)
{
	static const struct reply_seed token_seeds[] = {
		{
			"minimal",
			"{\"access_token\":\"at-1\",\"token_type\":\"Bearer\"}",
			0, 200, 0U, 0U, 0, "at-1", "", 3600U
		},
		{
			"full",
			"{\"access_token\":\"at-2\",\"token_type\":\"bearer\",\"expires_in\":1800,\"refresh_token\":\"rt-2\",\"scope\":\"Mail.Read offline_access\",\"id_token\":\"id-2\"}",
			0, 200, 0U, 0U, 0, "at-2", "rt-2", 1800U
		},
		{
			"clamp-low",
			"{\"access_token\":\"at-3\",\"token_type\":\"BEARER\",\"expires_in\":5}",
			0, 200, 0U, 0U, 0, "at-3", "", 60U
		},
		{
			"clamp-high",
			"{\"access_token\":\"at-4\",\"token_type\":\"Bearer\",\"expires_in\":999999999}",
			0, 200, 0U, 0U, 0, "at-4", "", 86400U
		},
		{
			"nested-ext",
			"{\"access_token\":\"at-5\",\"token_type\":\"Bearer\",\"expires_in\":7200,\"ext\":{\"k\":[1,true,null,\"v\"]},\"scope\":\"openid\"}",
			0, 200, 0U, 0U, 0, "at-5", "", 7200U
		}
	};
	static const struct reply_seed error_seeds[] = {
		{
			"invalid-grant-aadsts",
			"{\"error\":\"invalid_grant\",\"error_description\":\"AADSTS70000: token expired\"}",
			0, 400, 0U, KL_ONLINE_SIGN_IN, 1, "", "AADSTS70000", 0U
		},
		{
			"interaction-claims",
			"{\"error\":\"interaction_required\",\"claims\":\"{\\\"access_token\\\":{}}\"}",
			0, 400, 0U, KL_ONLINE_SIGN_IN, 0, "", "interaction_required", 0U
		},
		{
			"login-required",
			"{\"error\":\"login_required\"}",
			0, 400, 0U, KL_ONLINE_SIGN_IN, 0, "", "login_required", 0U
		},
		{
			"consent-required",
			"{\"error\":\"consent_required\"}",
			0, 400, 0U, KL_ONLINE_SIGN_IN, 0, "", "consent_required", 0U
		},
		{
			"temp-unavail-429",
			"{\"error\":\"temporarily_unavailable\"}",
			0, 429, 45U, KL_ONLINE_SERVER, 0, "", "temporarily_unavailable", 0U
		},
		{
			"server-error-500",
			"{\"error\":\"server_error\",\"error_description\":\"internal failure\"}",
			0, 500, 60U, KL_ONLINE_SERVER, 0, "", "server_error", 0U
		}
	};
	static const int http_statuses[] = { 200, 302, 400, 401, 403, 429, 500, 503 };
	const struct reply_seed *a;
	const struct reply_seed *b;
	struct ac_grant grant;
	struct ac_failure failure;
	struct ac_response response;
	unsigned char *buffer;
	size_t token_count;
	size_t error_count;
	size_t all_count;
	size_t idx_a;
	size_t idx_b;
	size_t len;
	size_t i;
	unsigned long round;
	int error;

	/* Verifies every unmutated token JSON seed produces the expected grant fields. */
	token_count = sizeof(token_seeds) / sizeof(token_seeds[0]);
	for (i = 0U; i < token_count; i++) {
		error = ac_grant_parse(token_seeds[i].bytes, strlen(token_seeds[i].bytes), &grant);
		CHECK(error == token_seeds[i].expected_error);
		if (error == 0) {
			CHECK(strcmp(grant.access, token_seeds[i].expected_text) == 0);
			CHECK(grant.expires == token_seeds[i].expected_expires);
			if (token_seeds[i].expected_detail[0] != '\0')
				CHECK(strcmp(grant.refresh, token_seeds[i].expected_detail) == 0);
		}
		pk_crypto_wipe(&grant, sizeof(grant));
	}

	/* Verifies every unmutated error JSON seed produces the expected classification. */
	error_count = sizeof(error_seeds) / sizeof(error_seeds[0]);
	for (i = 0U; i < error_count; i++) {
		memset(&response, 0, sizeof(response));
		response.status = error_seeds[i].expected_status;
		response.retry_after = (error_seeds[i].expected_status == 429) ? 45U : 0U;
		response.body = (char *)error_seeds[i].bytes;
		response.length = strlen(error_seeds[i].bytes);
		ac_refresh_classify(0, &response, &failure);
		CHECK(failure.result == error_seeds[i].expected_result);
		CHECK(failure.forget == error_seeds[i].expected_forget);
		CHECK(failure.retry_after == error_seeds[i].expected_retry);
		CHECK(strcmp(failure.detail, error_seeds[i].expected_detail) == 0);
	}

	/* Allocates one reusable mutation buffer for all OAuth JSON fuzz rounds. */
	buffer = malloc(REPLY_BUF_MAX);
	CHECK(buffer != NULL);
	if (buffer == NULL)
		return;

	/* Runs deterministic mutated inputs through ac_grant_parse and ac_refresh_classify. */
	all_count = token_count + error_count;
	for (round = 0UL; round < rounds; round++) {
		idx_a = next_range(all_count);
		idx_b = next_range(all_count);
		a = idx_a < token_count ? &token_seeds[idx_a] : &error_seeds[idx_a - token_count];
		b = idx_b < token_count ? &token_seeds[idx_b] : &error_seeds[idx_b - token_count];
		len = mutate_bytes(buffer,
				   AC_HTTPS_BODY_MAX + 64U,
				   (const unsigned char *)a->bytes,
				   strlen(a->bytes),
				   (const unsigned char *)b->bytes,
				   strlen(b->bytes));

		if ((round & 1UL) == 0UL) {
			error = ac_grant_parse((const char *)buffer, len, &grant);
			if (error == 0) {
				CHECK(grant.access[0] != '\0');
				CHECK(grant.expires >= AC_EXPIRES_MIN && grant.expires <= AC_EXPIRES_MAX);
			}
			pk_crypto_wipe(&grant, sizeof(grant));
		} else {
			memset(&response, 0, sizeof(response));
			response.status = http_statuses[next_range(sizeof(http_statuses) / sizeof(http_statuses[0]))];
			response.retry_after = (unsigned)next_range(1000U);
			response.body = (char *)buffer;
			response.length = len;
			ac_refresh_classify(0, &response, &failure);
			CHECK(failure.detail[sizeof(failure.detail) - 1U] == '\0');
			CHECK(failure.claims[sizeof(failure.claims) - 1U] == '\0');
		}
	}

	free(buffer);
}
#endif

#ifdef TARGET_APPLE
/* Runs one IMAP attempt through apple.c's try_one_login using active_stream. */
static enum ac_imap_outcome
run_apple_once(
	const unsigned char *bytes,
	size_t length,
	size_t piece_max,
	int clean_eof,
	int stall_at_end,
	int want_read_every,
	int poll_step_ms,
	int64_t *elapsed_ms)
{
	struct ac_endpoint imap;
	enum ac_imap_outcome outcome;
	int64_t start_ms;
	int64_t deadline;

	/* Configures the fake stream and 30-second IMAP deadline. */
	memset(&imap, 0, sizeof(imap));
	imap.host = "127.0.0.1";
	imap.port = 993U;
	stream_reset(bytes, length, piece_max, clean_eof, stall_at_end, want_read_every, poll_step_ms);
	start_ms = ac_clock_now_ms();
	deadline = start_ms + AC_APPLE_TOTAL_MS;

	/* Executes the full greeting -> LOGIN -> reply -> LOGOUT exchange. */
	outcome = try_one_login(&imap, "user", "pass-word", deadline);
	*elapsed_ms = ac_clock_now_ms() - start_ms;

	/* Succeeded: returns the classified IMAP outcome. */
	return outcome;
}

/* Verifies clean Apple IMAP seeds and runs mutated IMAP response rounds. */
static void
run_apple_tests(
	unsigned long rounds)
{
	static const struct reply_seed seeds[] = {
		{
			"greeting-ok",
			"* OK [CAPABILITY IMAP4rev1] ready\r\na1 OK LOGIN completed\r\n* BYE logging out\r\na2 OK LOGOUT completed\r\n",
			0, (int)AC_IMAP_OK, 0U, 0U, 0, "", "", 0U
		},
		{
			"untagged-ok-ci",
			"* OK ready\r\n* CAPABILITY IMAP4rev1 IDLE\r\na1 ok authenticated\r\na2 OK done\r\n",
			0, (int)AC_IMAP_OK, 0U, 0U, 0, "", "", 0U
		},
		{
			"login-no",
			"* OK ready\r\na1 NO [AUTHENTICATIONFAILED] wrong password\r\na2 OK bye\r\n",
			0, (int)AC_IMAP_REFUSED, 0U, 0U, 0, "", "", 0U
		},
		{
			"login-bad",
			"* OK ready\r\na1 BAD syntax error\r\na2 OK bye\r\n",
			0, (int)AC_IMAP_REFUSED, 0U, 0U, 0, "", "", 0U
		},
		{
			"greeting-bye",
			"* BYE server busy\r\n",
			0, (int)AC_IMAP_SERVER, 0U, 0U, 0, "", "", 0U
		},
		{
			"literal-zero",
			"* OK ready\r\n* OK [ALERT] {0}\r\na1 OK LOGIN completed\r\na2 OK bye\r\n",
			0, (int)AC_IMAP_OK, 0U, 0U, 0, "", "", 0U
		},
		{
			"literal-body",
			"* OK ready\r\n* OK [ALERT] {5}\r\nhello\r\na1 OK LOGIN completed\r\n",
			0, (int)AC_IMAP_SERVER, 0U, 0U, 0, "", "", 0U
		}
	};
	static const size_t piece_table[] = { 1U, 2U, 3U, 7U, 17U, 64U, 512U, 4096U };
	const struct reply_seed *a;
	const struct reply_seed *b;
	unsigned char *buffer;
	enum ac_imap_outcome outcome;
	int64_t elapsed_ms;
	size_t seed_count;
	size_t seed_len;
	size_t len;
	size_t piece;
	size_t i;
	size_t j;
	unsigned long round;
	int clean_eof;
	int stall;
	int want_every;
	int step_ms;

	/* Verifies every unmutated IMAP seed across 1-byte, small and full-buffer pieces. */
	seed_count = sizeof(seeds) / sizeof(seeds[0]);
	for (i = 0U; i < seed_count; i++) {
		seed_len = strlen(seeds[i].bytes);
		for (j = 0U; j < 3U; j++) {
			piece = 1U;
			if (j == 1U)
				piece = 11U;
			else if (j == 2U)
				piece = seed_len;
			outcome = run_apple_once((const unsigned char *)seeds[i].bytes,
						 seed_len,
						 piece,
						 1,
						 0,
						 j == 0U ? 5 : 0,
						 10,
						 &elapsed_ms);
			CHECK((int)outcome == seeds[i].expected_status);
			CHECK(elapsed_ms >= 0 && elapsed_ms <= AC_APPLE_TOTAL_MS);
		}
	}

	/* Verifies stalled IMAP stream stops within the 30-second fake clock limit. */
	outcome = run_apple_once((const unsigned char *)"* OK ready\r\n* CAPABILITY IMAP4rev1\r\n",
				 35U,
				 7U,
				 0,
				 1,
				 0,
				 1000,
				 &elapsed_ms);
	CHECK(outcome == AC_IMAP_SERVER);
	CHECK(elapsed_ms == AC_APPLE_TOTAL_MS);

	/* Allocates one reusable mutation buffer for all IMAP fuzz rounds. */
	buffer = malloc(REPLY_BUF_MAX);
	CHECK(buffer != NULL);
	if (buffer == NULL)
		return;

	/* Runs deterministic mutated IMAP streams with varying piece sizes and fake clock steps. */
	for (round = 0UL; round < rounds; round++) {
		a = &seeds[next_range(seed_count)];
		b = &seeds[next_range(seed_count)];
		len = mutate_bytes(buffer,
				   AC_APPLE_LINE_MAX * 3U,
				   (const unsigned char *)a->bytes,
				   strlen(a->bytes),
				   (const unsigned char *)b->bytes,
				   strlen(b->bytes));
		piece = piece_table[next_range(sizeof(piece_table) / sizeof(piece_table[0]))];
		clean_eof = (int)next_range(2U);
		stall = (next_range(32U) == 0U) ? 1 : 0;
		want_every = (next_range(8U) == 0U) ? (int)(1U + next_range(7U)) : 0;
		step_ms = stall != 0 ? 5000 : (int)(1U + next_range(200U));

		outcome = run_apple_once(buffer, len, piece, clean_eof, stall, want_every, step_ms, &elapsed_ms);
		CHECK(elapsed_ms >= 0 && elapsed_ms <= AC_APPLE_TOTAL_MS);
		CHECK(active_stream.read_calls <= REPLY_CALLS_MAX);
		CHECK(active_stream.poll_calls <= REPLY_CALLS_MAX);
		CHECK(outcome == AC_IMAP_OK ||
		      outcome == AC_IMAP_REFUSED ||
		      outcome == AC_IMAP_OFFLINE ||
		      outcome == AC_IMAP_SERVER);
	}

	free(buffer);
}
#endif
