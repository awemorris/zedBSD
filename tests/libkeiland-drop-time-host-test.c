/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for drop-pipe reading deadlines and limits in clipboard.c.
 */

#include "userland/desktop/libkeiland/ui/clipboard.c"

#include <pthread.h>
#include <stdio.h>
#include <time.h>

/* Parameters passed to a pipe writer thread. */
struct drop_writer {
	int write_fd;
	int stop_fd;
	const char *payload;
	size_t length;
	unsigned delay_ms;
	unsigned drip_ms;
};

static uint64_t monotonic_ms(void);
static void wait_ms(unsigned ms);
static void write_all(int fd, const char *bytes, size_t length);
static void *writer_bulk(void *arg);
static void *writer_silent(void *arg);
static void *writer_drip(void *arg);
static int case_bulk_100k(void);
static int case_silent_timeout(void);
static int case_drip_total_timeout(void);
static int case_short_eof(void);
static int case_over_limit(void);
static int case_delayed_1k(void);

/*
 * Supplies the monotonic millisecond clock used by clipboard_drop_read.
 */
uint64_t
keiui_clock_ms(void)
{
	uint64_t now;

	/* Reads the host monotonic clock in milliseconds. */
	now = monotonic_ms();

	/* Succeeded: reports the current time in milliseconds. */
	return now;
}

/* Stubs unreachable Wayland and window helpers retained by ASan global listeners. */
double
keiui_window_pixels(
	const struct kl_window *window,
	double units)
{
	(void)window;
	return units;
}

/* Stubs shared-memory buffer teardown retained by drag-icon cleanup. */
void
keiui_shm_free(
	struct keiui_shm_buffer *buffer)
{
	(void)buffer;
}

/* Stubs window event queueing retained by listener callbacks. */
struct kl_window_event *
keiui_window_push(
	struct kl_window *window,
	unsigned kind)
{
	(void)window;
	(void)kind;
	return NULL;
}

/* Stubs Wayland fixed-point conversion retained by drag callbacks. */
double
wl_fixed_to_double(
	wl_fixed_t fixed)
{
	return (double)fixed / 256.0;
}

/* Stubs surface destruction retained by drag-icon cleanup. */
void
wl_surface_destroy(
	struct wl_surface *object)
{
	(void)object;
}

/* Stubs data-offer listener registration retained by device listener. */
int
wl_data_offer_add_listener(
	struct wl_data_offer *wl_data_offer,
	const struct wl_data_offer_listener *listener,
	void *data)
{
	(void)wl_data_offer;
	(void)listener;
	(void)data;
	return 0;
}

/* Stubs data-offer acceptance retained by drag enter handler. */
void
wl_data_offer_accept(
	struct wl_data_offer *wl_data_offer,
	uint32_t serial,
	const char *mime_type)
{
	(void)wl_data_offer;
	(void)serial;
	(void)mime_type;
}

/* Stubs data-offer destruction retained by listener callbacks. */
void
wl_data_offer_destroy(
	struct wl_data_offer *wl_data_offer)
{
	(void)wl_data_offer;
}

/* Stubs data-offer action selection retained by drag answer handler. */
void
wl_data_offer_set_actions(
	struct wl_data_offer *wl_data_offer,
	uint32_t dnd_actions,
	uint32_t preferred_action)
{
	(void)wl_data_offer;
	(void)dnd_actions;
	(void)preferred_action;
}

/* Stubs data-source destruction retained by source listener callbacks. */
void
wl_data_source_destroy(
	struct wl_data_source *wl_data_source)
{
	(void)wl_data_source;
}

/* Stubs Wayland display flushing retained by drag answer handler. */
int
wl_display_flush(
	struct wl_display *display)
{
	(void)display;
	return 0;
}

/* Stubs Wayland proxy version lookup retained by drag answer handler. */
uint32_t
wl_proxy_get_version(
	struct wl_proxy *proxy)
{
	(void)proxy;
	return 0U;
}

/*
 * Runs all drop-pipe reading test cases and reports pass or fail.
 */
int
main(void)
{
	int passed;
	int failed;
	int ok;

	/* Ignores SIGPIPE so writers stopped early by reader errors exit cleanly. */
	(void)signal(SIGPIPE, SIG_IGN);

	passed = 0;
	failed = 0;

	/* Case (a): 100 KB written in one burst succeeds with matching contents. */
	ok = case_bulk_100k();
	if (ok) {
		passed++;
	} else {
		failed++;
	}

	/* Case (b): silent pipe times out around CLIPBOARD_RECEIVE_MS. */
	ok = case_silent_timeout();
	if (ok) {
		passed++;
	} else {
		failed++;
	}

	/* Case (c): steady 1-byte drips time out around CLIPBOARD_DROP_MS. */
	ok = case_drip_total_timeout();
	if (ok) {
		passed++;
	} else {
		failed++;
	}

	/* Case (d): 3 bytes followed by EOF succeeds with 3 bytes. */
	ok = case_short_eof();
	if (ok) {
		passed++;
	} else {
		failed++;
	}

	/* Case (e): limit + 1 bytes fails with E2BIG. */
	ok = case_over_limit();
	if (ok) {
		passed++;
	} else {
		failed++;
	}

	/* Case (f): 1 KB arriving after a 1.5 second pause succeeds. */
	ok = case_delayed_1k();
	if (ok) {
		passed++;
	} else {
		failed++;
	}

	/* Reports the summary line and exits with failure if any case failed. */
	if (failed != 0) {
		printf("libkeiland-drop-time: FAIL (%d passed, %d failed)\n", passed, failed);
		return 1;
	}

	/* Succeeded: all test cases passed. */
	printf("libkeiland-drop-time: PASS (%d cases)\n", passed);
	return 0;
}

/* Reads CLOCK_MONOTONIC in milliseconds. */
static uint64_t
monotonic_ms(void)
{
	struct timespec ts;
	uint64_t ms;

	/* Queries the monotonic clock. */
	memset(&ts, 0, sizeof(ts));
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	ms = (uint64_t)ts.tv_sec * 1000U + (uint64_t)(ts.tv_nsec / 1000000L);

	/* Succeeded: returns the millisecond timestamp. */
	return ms;
}

/* Sleeps for the given number of milliseconds, resuming on EINTR. */
static void
wait_ms(
	unsigned ms)
{
	struct timespec req;
	struct timespec rem;
	int status;

	/* Converts milliseconds to timespec fields. */
	req.tv_sec = (time_t)(ms / 1000U);
	req.tv_nsec = (long)((ms % 1000U) * 1000000U);

	/* Sleeps until the full duration elapses. */
	for (;;) {
		status = nanosleep(&req, &rem);
		if (status == 0)
			break;
		if (errno != EINTR)
			break;
		req = rem;
	}
}

/* Writes all bytes to fd until complete or an unrecoverable error occurs. */
static void
write_all(
	int fd,
	const char *bytes,
	size_t length)
{
	size_t written;
	ssize_t count;

	/* Loops until the entire buffer has been written or the pipe breaks. */
	written = 0U;
	while (written < length) {
		count = write(fd, bytes + written, length - written);
		if (count < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (count == 0)
			break;
		written += (size_t)count;
	}
}

/* Optional initial delay, then writes payload and closes the write end. */
static void *
writer_bulk(
	void *arg)
{
	struct drop_writer *writer;

	writer = arg;

	/* Waits before sending when a startup pause is requested. */
	if (writer->delay_ms != 0U)
		wait_ms(writer->delay_ms);

	/* Sends the payload and closes the pipe to signal EOF. */
	if (writer->length != 0U)
		write_all(writer->write_fd, writer->payload, writer->length);
	close(writer->write_fd);

	/* Succeeded: writer thread finished. */
	return NULL;
}

/* Holds the write end open without sending until stop_fd closes. */
static void *
writer_silent(
	void *arg)
{
	struct drop_writer *writer;
	struct pollfd stop_poll;
	int status;

	writer = arg;

	/* Blocks until the reader signals completion through stop_fd. */
	for (;;) {
		stop_poll.fd = writer->stop_fd;
		stop_poll.events = POLLIN;
		stop_poll.revents = 0;
		status = poll(&stop_poll, 1, -1);
		if (status < 0 && errno == EINTR)
			continue;
		break;
	}

	/* Closes both descriptors before exiting. */
	close(writer->write_fd);
	close(writer->stop_fd);

	/* Succeeded: silent writer exited cleanly. */
	return NULL;
}

/* Writes one byte every drip_ms until stop_fd closes or the pipe breaks. */
static void *
writer_drip(
	void *arg)
{
	struct drop_writer *writer;
	struct pollfd stop_poll;
	char byte;
	ssize_t count;
	int status;

	writer = arg;
	byte = 'd';

	/* Repeatedly waits drip_ms and sends one byte until stopped. */
	for (;;) {
		stop_poll.fd = writer->stop_fd;
		stop_poll.events = POLLIN;
		stop_poll.revents = 0;
		status = poll(&stop_poll, 1, (int)writer->drip_ms);
		if (status > 0)
			break;
		if (status < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		/* Sends a single byte to keep resetting the idle deadline. */
		count = write(writer->write_fd, &byte, 1U);
		if (count <= 0)
			break;
	}

	/* Closes both descriptors before exiting. */
	close(writer->write_fd);
	close(writer->stop_fd);

	/* Succeeded: drip writer exited cleanly. */
	return NULL;
}

/* Verifies that a 100 KB transfer completes with exact byte equality. */
static int
case_bulk_100k(void)
{
	struct drop_writer writer;
	pthread_t thread;
	size_t expected_len;
	size_t index;
	size_t length;
	char *expected;
	char *data;
	int pipes[2];
	int status;
	int error;
	int cmp;
	int match;

	/* Prepares a 100 KB deterministic payload. */
	expected_len = 100U * 1024U;
	expected = malloc(expected_len);
	if (expected == NULL) {
		fprintf(stderr, "case_bulk_100k: malloc failed\n");
		return 0;
	}

	/* Fills the expected buffer with a deterministic byte pattern. */
	for (index = 0U; index < expected_len; index++)
		expected[index] = (char)((index * 31U + 7U) & 0xffU);

	/* Creates the data pipe. */
	status = pipe(pipes);
	if (status != 0) {
		fprintf(stderr, "case_bulk_100k: pipe failed\n");
		free(expected);
		return 0;
	}

	/* Starts the writer thread to send all 100 KB at once. */
	memset(&writer, 0, sizeof(writer));
	writer.write_fd = pipes[1];
	writer.stop_fd = -1;
	writer.payload = expected;
	writer.length = expected_len;
	status = pthread_create(&thread, NULL, writer_bulk, &writer);
	if (status != 0) {
		fprintf(stderr, "case_bulk_100k: pthread_create failed\n");
		close(pipes[0]);
		close(pipes[1]);
		free(expected);
		return 0;
	}

	/* Reads the dropped stream through clipboard_drop_read. */
	data = NULL;
	length = 0U;
	error = clipboard_drop_read(pipes[0], 1024U * 1024U, &data, &length);
	close(pipes[0]);
	(void)pthread_join(thread, NULL);

	/* Verifies success, length, and byte-for-byte contents. */
	match = 0;
	if (error == 0 && length == expected_len && data != NULL) {
		cmp = memcmp(data, expected, expected_len);
		if (cmp == 0)
			match = 1;
	}

	/* Fails if the received bytes do not match. */
	if (!match) {
		fprintf(stderr, "case_bulk_100k: error=%d length=%zu expected=%zu\n", error, length, expected_len);
		free(data);
		free(expected);
		return 0;
	}

	/* Succeeded: frees buffers and reports pass. */
	free(data);
	free(expected);
	return 1;
}

/* Verifies that a silent pipe returns ETIMEDOUT around CLIPBOARD_RECEIVE_MS. */
static int
case_silent_timeout(void)
{
	struct drop_writer writer;
	pthread_t thread;
	uint64_t start;
	uint64_t elapsed;
	size_t length;
	char *data;
	int pipes[2];
	int ctrl[2];
	int status;
	int error;

	/* Creates the data pipe. */
	status = pipe(pipes);
	if (status != 0) {
		fprintf(stderr, "case_silent_timeout: pipe failed\n");
		return 0;
	}

	/* Creates the control pipe used to wake the silent writer. */
	status = pipe(ctrl);
	if (status != 0) {
		fprintf(stderr, "case_silent_timeout: ctrl pipe failed\n");
		close(pipes[0]);
		close(pipes[1]);
		return 0;
	}

	/* Starts a silent writer that keeps the pipe open until stopped. */
	memset(&writer, 0, sizeof(writer));
	writer.write_fd = pipes[1];
	writer.stop_fd = ctrl[0];
	status = pthread_create(&thread, NULL, writer_silent, &writer);
	if (status != 0) {
		fprintf(stderr, "case_silent_timeout: pthread_create failed\n");
		close(pipes[0]);
		close(pipes[1]);
		close(ctrl[0]);
		close(ctrl[1]);
		return 0;
	}

	/* Measures how long clipboard_drop_read waits before timing out. */
	data = NULL;
	length = 0U;
	start = monotonic_ms();
	error = clipboard_drop_read(pipes[0], 65536U, &data, &length);
	elapsed = monotonic_ms() - start;

	/* Stops the writer and frees any partial allocation. */
	close(pipes[0]);
	close(ctrl[1]);
	(void)pthread_join(thread, NULL);
	free(data);

	/* Verifies ETIMEDOUT and that elapsed time is around 2 seconds. */
	if (error != ETIMEDOUT || elapsed < 1900U || elapsed > 3500U) {
		fprintf(stderr, "case_silent_timeout: error=%d elapsed=%llu ms\n", error, (unsigned long long)elapsed);
		return 0;
	}

	/* Succeeded: silent timeout matched expectations. */
	return 1;
}

/* Verifies that a slow drip hits the total CLIPBOARD_DROP_MS timeout in 5 to 6 seconds. */
static int
case_drip_total_timeout(void)
{
	struct drop_writer writer;
	pthread_t thread;
	uint64_t start;
	uint64_t elapsed;
	size_t length;
	char *data;
	int pipes[2];
	int ctrl[2];
	int status;
	int error;

	/* Creates the data pipe. */
	status = pipe(pipes);
	if (status != 0) {
		fprintf(stderr, "case_drip_total_timeout: pipe failed\n");
		return 0;
	}

	/* Creates the control pipe used to stop the drip writer. */
	status = pipe(ctrl);
	if (status != 0) {
		fprintf(stderr, "case_drip_total_timeout: ctrl pipe failed\n");
		close(pipes[0]);
		close(pipes[1]);
		return 0;
	}

	/* Starts a writer that drips 1 byte every 500 ms indefinitely. */
	memset(&writer, 0, sizeof(writer));
	writer.write_fd = pipes[1];
	writer.stop_fd = ctrl[0];
	writer.drip_ms = 500U;
	status = pthread_create(&thread, NULL, writer_drip, &writer);
	if (status != 0) {
		fprintf(stderr, "case_drip_total_timeout: pthread_create failed\n");
		close(pipes[0]);
		close(pipes[1]);
		close(ctrl[0]);
		close(ctrl[1]);
		return 0;
	}

	/* Measures how long clipboard_drop_read waits before hitting the total deadline. */
	data = NULL;
	length = 0U;
	start = monotonic_ms();
	error = clipboard_drop_read(pipes[0], 65536U, &data, &length);
	elapsed = monotonic_ms() - start;

	/* Stops the writer and frees partial data. */
	close(pipes[0]);
	close(ctrl[1]);
	(void)pthread_join(thread, NULL);
	free(data);

	/* Verifies ETIMEDOUT within 5 to 6 seconds after receiving some dripped bytes. */
	if (error != ETIMEDOUT || length == 0U || elapsed < 5000U || elapsed > 6000U) {
		fprintf(stderr,
			"case_drip_total_timeout: error=%d length=%zu elapsed=%llu ms\n",
			error,
			length,
			(unsigned long long)elapsed);
		return 0;
	}

	/* Succeeded: total deadline stopped the slow drip. */
	return 1;
}

/* Verifies that writing 3 bytes and closing succeeds with 3 bytes. */
static int
case_short_eof(void)
{
	struct drop_writer writer;
	pthread_t thread;
	size_t length;
	char *data;
	int pipes[2];
	int status;
	int error;
	int cmp;
	int match;

	/* Creates the data pipe. */
	status = pipe(pipes);
	if (status != 0) {
		fprintf(stderr, "case_short_eof: pipe failed\n");
		return 0;
	}

	/* Starts a writer that sends 3 bytes and immediately closes. */
	memset(&writer, 0, sizeof(writer));
	writer.write_fd = pipes[1];
	writer.stop_fd = -1;
	writer.payload = "abc";
	writer.length = 3U;
	status = pthread_create(&thread, NULL, writer_bulk, &writer);
	if (status != 0) {
		fprintf(stderr, "case_short_eof: pthread_create failed\n");
		close(pipes[0]);
		close(pipes[1]);
		return 0;
	}

	/* Reads the 3 bytes until EOF. */
	data = NULL;
	length = 0U;
	error = clipboard_drop_read(pipes[0], 65536U, &data, &length);
	close(pipes[0]);
	(void)pthread_join(thread, NULL);

	/* Verifies success and the exact 3 bytes. */
	match = 0;
	if (error == 0 && length == 3U && data != NULL) {
		cmp = memcmp(data, "abc", 3U);
		if (cmp == 0)
			match = 1;
	}

	/* Frees the buffer and fails if the contents did not match. */
	free(data);
	if (!match) {
		fprintf(stderr, "case_short_eof: error=%d length=%zu\n", error, length);
		return 0;
	}

	/* Succeeded: 3-byte EOF transfer passed. */
	return 1;
}

/* Verifies that writing limit + 1 bytes returns E2BIG. */
static int
case_over_limit(void)
{
	struct drop_writer writer;
	pthread_t thread;
	char payload[101];
	size_t length;
	char *data;
	int pipes[2];
	int status;
	int error;

	/* Fills a payload of limit + 1 bytes. */
	memset(payload, 'A', sizeof(payload));

	/* Creates the data pipe. */
	status = pipe(pipes);
	if (status != 0) {
		fprintf(stderr, "case_over_limit: pipe failed\n");
		return 0;
	}

	/* Starts a writer that sends 101 bytes against a 100-byte limit. */
	memset(&writer, 0, sizeof(writer));
	writer.write_fd = pipes[1];
	writer.stop_fd = -1;
	writer.payload = payload;
	writer.length = sizeof(payload);
	status = pthread_create(&thread, NULL, writer_bulk, &writer);
	if (status != 0) {
		fprintf(stderr, "case_over_limit: pthread_create failed\n");
		close(pipes[0]);
		close(pipes[1]);
		return 0;
	}

	/* Reads with a 100-byte limit. */
	data = NULL;
	length = 0U;
	error = clipboard_drop_read(pipes[0], 100U, &data, &length);
	close(pipes[0]);
	(void)pthread_join(thread, NULL);
	free(data);

	/* Verifies E2BIG was reported. */
	if (error != E2BIG) {
		fprintf(stderr, "case_over_limit: error=%d length=%zu\n", error, length);
		return 0;
	}

	/* Succeeded: limit overflow was rejected with E2BIG. */
	return 1;
}

/* Verifies that a 1 KB transfer starting after a 1.5 second pause succeeds. */
static int
case_delayed_1k(void)
{
	struct drop_writer writer;
	pthread_t thread;
	char expected[1024];
	size_t index;
	size_t length;
	char *data;
	int pipes[2];
	int status;
	int error;
	int cmp;
	int match;

	/* Prepares a 1 KB deterministic payload. */
	for (index = 0U; index < sizeof(expected); index++)
		expected[index] = (char)((index * 17U + 3U) & 0xffU);

	/* Creates the data pipe. */
	status = pipe(pipes);
	if (status != 0) {
		fprintf(stderr, "case_delayed_1k: pipe failed\n");
		return 0;
	}

	/* Starts a writer that sleeps 1.5 seconds before sending 1 KB. */
	memset(&writer, 0, sizeof(writer));
	writer.write_fd = pipes[1];
	writer.stop_fd = -1;
	writer.payload = expected;
	writer.length = sizeof(expected);
	writer.delay_ms = 1500U;
	status = pthread_create(&thread, NULL, writer_bulk, &writer);
	if (status != 0) {
		fprintf(stderr, "case_delayed_1k: pthread_create failed\n");
		close(pipes[0]);
		close(pipes[1]);
		return 0;
	}

	/* Reads the delayed 1 KB payload. */
	data = NULL;
	length = 0U;
	error = clipboard_drop_read(pipes[0], 65536U, &data, &length);
	close(pipes[0]);
	(void)pthread_join(thread, NULL);

	/* Verifies success and matching payload contents. */
	match = 0;
	if (error == 0 && length == sizeof(expected) && data != NULL) {
		cmp = memcmp(data, expected, sizeof(expected));
		if (cmp == 0)
			match = 1;
	}

	/* Frees the buffer and fails if the contents did not match. */
	free(data);
	if (!match) {
		fprintf(stderr, "case_delayed_1k: error=%d length=%zu\n", error, length);
		return 0;
	}

	/* Succeeded: delayed 1 KB transfer passed. */
	return 1;
}
