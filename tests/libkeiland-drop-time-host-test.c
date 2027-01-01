/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for drop-pipe reading deadlines and limits in clipboard.c, and
 * for the reading of a drop by the name of its type.
 */

/* poll of clipboard.c waits on the test's clock while a case runs one of its own; <poll.h> is taken in before the name changes. */
#include <poll.h>

static int test_poll(struct pollfd *descriptors, nfds_t count, int timeout);
#define poll(descriptors, count, timeout) test_poll((descriptors), (count), (timeout))

#include "userland/desktop/libkeiland/ui/clipboard.c"

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>

/* The offered types a case's source answers, and what it sends for each. */
struct drop_type {
	const char *name;
	const char *payload;
};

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
static int case_offer_types(void);
static int case_read_by_name(void);
static int case_read_deadline(void);
static int case_read_own(void);
static void window_begin(void);
static void window_end(void);
static void drag_in(const struct drop_type *types, unsigned count);
static int read_is(const char *type, size_t limit, int wanted, const char *bytes);
static int names_are(const struct drop_type *types, unsigned count);
static unsigned open_descriptors(void);
static int expect(int holds, const char *what);

/* The window of the cases that read by name, what its source sends, and the clock while it is the test's own. */
static struct kl_window window;
static const struct drop_type *source_types;
static unsigned source_count;
static int source_silent;
static int held[8];
static unsigned held_count;
static unsigned receive_count;
static int clock_own;
static uint64_t clock_now;
static char surface_token;
static char offer_token;
static char source_token;

/*
 * Supplies the monotonic millisecond clock used by clipboard_drop_read.
 */
uint64_t
keiui_clock_ms(void)
{
	uint64_t now;

	/* A case's own clock moves only as its waits do. */
	if (clock_own)
		return clock_now;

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

/* Records a request to read the offer: the source writes what it has for the type, or holds the pipe and writes nothing. */
void
wl_data_offer_receive(
	struct wl_data_offer *wl_data_offer,
	const char *mime_type,
	int32_t fd)
{
	unsigned index;
	int same;

	(void)wl_data_offer;
	receive_count++;
	if (source_silent) {
		if (held_count < sizeof(held) / sizeof(held[0])) {
			held[held_count] = dup(fd);
			held_count++;
		}
		return;
	}

	/* What the source has for the type; the pipe holds these short payloads. */
	for (index = 0U; index < source_count; index++) {
		same = strcmp(source_types[index].name, mime_type);
		if (same == 0)
			write_all(fd, source_types[index].payload, strlen(source_types[index].payload));
	}
}

/* Stubs the end of a drop. */
void
wl_data_offer_finish(
	struct wl_data_offer *wl_data_offer)
{
	(void)wl_data_offer;
}

/* Stubs the data device's release at the window's close. */
void
wl_data_device_release(
	struct wl_data_device *wl_data_device)
{
	(void)wl_data_device;
}

/* Stubs the destruction of a paste's question at the window's close. */
void
wl_callback_destroy(
	struct wl_callback *wl_callback)
{
	(void)wl_callback;
}

/* Stubs the data device manager's destruction at the window's close. */
void
wl_data_device_manager_destroy(
	struct wl_data_device_manager *wl_data_device_manager)
{
	(void)wl_data_device_manager;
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

	/* Case (g): the names of a drag's types, while it is over the window. */
	ok = case_offer_types();
	if (ok) {
		passed++;
	} else {
		failed++;
	}

	/* Case (h): types read by their names, with their limits. */
	ok = case_read_by_name();
	if (ok) {
		passed++;
	} else {
		failed++;
	}

	/* Case (i): five seconds for all the reads of one drop together. */
	ok = case_read_deadline();
	if (ok) {
		passed++;
	} else {
		failed++;
	}

	/* Case (j): the program's own drag is read without waiting. */
	ok = case_read_own();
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
	error = clipboard_drop_read(pipes[0], 1024U * 1024U, CLIPBOARD_DROP_MS, &data, &length);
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
	error = clipboard_drop_read(pipes[0], 65536U, CLIPBOARD_DROP_MS, &data, &length);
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
	error = clipboard_drop_read(pipes[0], 65536U, CLIPBOARD_DROP_MS, &data, &length);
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
	error = clipboard_drop_read(pipes[0], 65536U, CLIPBOARD_DROP_MS, &data, &length);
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
	error = clipboard_drop_read(pipes[0], 100U, CLIPBOARD_DROP_MS, &data, &length);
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
	error = clipboard_drop_read(pipes[0], 65536U, CLIPBOARD_DROP_MS, &data, &length);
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

/* Waits on the test's clock while a case runs one (nothing is ready, and the whole wait passes), else polls. */
static int
test_poll(
	struct pollfd *descriptors,
	nfds_t count,
	int timeout)
{
	int ready;

	/* What is ready now; a silent source has nothing. */
	if (clock_own) {
		ready = (poll)(descriptors, count, 0);
		if (ready == 0 && timeout > 0)
			clock_now += (uint64_t)timeout;
		return ready;
	}

	/* The host's own wait. */
	ready = (poll)(descriptors, count, timeout);
	return ready;
}

/* A window of its own record that takes text and any type, with no drag yet. */
static void
window_begin(void)
{
	int error;

	/* The window and its record. */
	memset(&window, 0, sizeof(window));
	window.data = &window.own_data;
	window.own_data.window = &window;
	window.surface = (struct wl_surface *)&surface_token;
	error = kl_window_accept_drops(&window, KL_DROP_TEXT | KL_DROP_ANY);
	(void)expect(error == 0, "the types are accepted");

	/* A source that writes, and nothing asked of it yet. */
	source_types = NULL;
	source_count = 0U;
	source_silent = 0;
	held_count = 0U;
	receive_count = 0U;
}

/* Closes the window and the pipes a silent source held. */
static void
window_end(void)
{
	unsigned index;

	for (index = 0U; index < held_count; index++)
		close(held[index]);
	held_count = 0U;
	keiui_clipboard_close(&window);
}

/* A drag with the types comes over the window. */
static void
drag_in(
	const struct drop_type *types,
	unsigned count)
{
	struct wl_data_offer *offer;
	unsigned index;

	/* The offer, each of its types, and its enter. */
	source_types = types;
	source_count = count;
	offer = (struct wl_data_offer *)&offer_token;
	clipboard_offer(&window.own_data, NULL, offer);
	for (index = 0U; index < count; index++)
		clipboard_type(&window.own_data, offer, types[index].name);
	clipboard_enter(&window.own_data, NULL, 1U, window.surface, 256, 512, offer);
}

/* Whether a read of the type gives the error wanted, and with 0 the bytes (NUL-ended), else no data. */
static int
read_is(
	const char *type,
	size_t limit,
	int wanted,
	const char *bytes)
{
	const char *name;
	char sentinel;
	char *data;
	size_t length;
	size_t size;
	int error;
	int difference;
	int same;

	/* Values a read must replace. */
	data = &sentinel;
	length = 99U;
	error = kl_window_receive_drop_type(&window, type, limit, &data, &length);
	if (error != wanted) {
		name = type;
		if (name == NULL)
			name = "(null)";
		fprintf(stderr, "read %s: error=%d wanted=%d\n", name, error, wanted);
		if (error == 0)
			free(data);
		return 0;
	}

	/* A failure gives nothing. */
	if (wanted != 0)
		return expect(data == NULL && length == 0U, "a failed read gives no data");

	/* The bytes, and the NUL after them. */
	size = strlen(bytes);
	same = 0;
	if (data != NULL && length == size) {
		difference = memcmp(data, bytes, size + 1U);
		same = difference == 0;
	}
	free(data);
	return expect(same, "the bytes read");
}

/* Whether the names of the drag over the window are the types', in their order. */
static int
names_are(
	const struct drop_type *types,
	unsigned count)
{
	const char *const *names;
	size_t listed;
	unsigned index;
	int same;

	/* Values the call must replace. */
	listed = 99U;
	names = kl_window_drop_offer_types(&window, &listed);
	if (count == 0U)
		return expect(names == NULL && listed == 0U, "no names without a drag");
	if (names == NULL || listed != count)
		return expect(0, "as many names as types");
	for (index = 0U; index < count; index++) {
		same = strcmp(names[index], types[index].name);
		if (same != 0)
			return expect(0, "the names in the source's order");
	}
	return 1;
}

/* How many descriptors the process has open (the directory's own among them each time). */
static unsigned
open_descriptors(void)
{
	DIR *directory;
	struct dirent *entry;
	unsigned count;

	count = 0U;
	directory = opendir("/proc/self/fd");
	if (directory == NULL)
		return 0U;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		count++;
	}
	(void)closedir(directory);
	return count;
}

/* Reports what does not hold; returns whether it does. */
static int
expect(
	int holds,
	const char *what)
{
	if (!holds)
		fprintf(stderr, "expected: %s\n", what);
	return holds;
}

/* The names are told from a drag's enter until it leaves. */
static int
case_offer_types(void)
{
	static const struct drop_type types[] = {
		{ "application/x-page", "" },
		{ "text/html", "" },
		{ "text/plain", "" }
	};
	int ok;

	window_begin();
	ok = names_are(NULL, 0U);
	drag_in(types, 3U);
	ok &= names_are(types, 3U);
	clipboard_leave(&window.own_data, NULL);
	ok &= names_are(NULL, 0U);
	window_end();
	return ok;
}

/* Types read one after another by their names. */
static int
case_read_by_name(void)
{
	static const struct drop_type types[] = {
		{ "text/html", "<b>hi</b>" },
		{ "text/plain", "hi" },
		{ "application/x-empty", "" }
	};
	unsigned before;
	unsigned after;
	int ok;

	/* No drag yet. */
	window_begin();
	ok = read_is("text/plain", 100U, ENOENT, NULL);

	/* Two in a row, then what cannot be read. */
	before = open_descriptors();
	drag_in(types, 3U);
	clipboard_drop(&window.own_data, NULL);
	ok &= read_is("text/html", 100U, 0, "<b>hi</b>");
	ok &= read_is("text/plain", 100U, 0, "hi");
	ok &= read_is("image/png", 100U, ENOENT, NULL);
	ok &= read_is("text/plain", 0U, EINVAL, NULL);
	ok &= read_is(NULL, 100U, EINVAL, NULL);

	/* The limit, one short of it, an empty one, and a read after a failed one. */
	ok &= read_is("text/html", 9U, 0, "<b>hi</b>");
	ok &= read_is("text/html", 8U, E2BIG, NULL);
	ok &= read_is("application/x-empty", 100U, 0, "");
	ok &= read_is("text/plain", 100U, 0, "hi");

	/* The drop's end takes the types with it, and no pipe is left. */
	kl_window_finish_drop(&window, KL_DND_COPY);
	ok &= read_is("text/plain", 100U, ENOENT, NULL);
	ok &= names_are(NULL, 0U);
	after = open_descriptors();
	ok &= expect(after == before, "no descriptor is left open");
	window_end();
	return ok;
}

/* A source that writes nothing: 2, 2 and 1 seconds, then nothing is asked of it. */
static int
case_read_deadline(void)
{
	static const struct drop_type types[] = {
		{ "text/html", "<b>hi</b>" },
		{ "text/plain", "hi" }
	};
	static const uint64_t waits[] = { 2000U, 2000U, 1000U, 0U };
	uint64_t start;
	char *data;
	size_t length;
	unsigned type;
	unsigned index;
	int error;
	int ok;

	window_begin();
	clock_own = 1;
	clock_now = 1000U;
	source_silent = 1;
	drag_in(types, 2U);
	clipboard_drop(&window.own_data, NULL);

	/* Each read waits what is left of the five seconds, the silence's two at the most. */
	ok = 1;
	for (index = 0U; index < 4U; index++) {
		start = clock_now;
		ok &= read_is("text/plain", 100U, ETIMEDOUT, NULL);
		if (clock_now - start != waits[index]) {
			fprintf(stderr, "read %u waited %llu ms\n", index, (unsigned long long)(clock_now - start));
			ok = 0;
		}
	}
	ok &= expect(receive_count == 3U, "nothing is asked once the time is used");

	/* The drop's own reading counts with them. */
	error = kl_window_receive_drop(&window, &data, &length, &type);
	ok &= expect(error == ETIMEDOUT && data == NULL && receive_count == 3U, "the drop is not read past the time");

	/* A new drag has its own five seconds. */
	drag_in(types, 2U);
	source_silent = 0;
	ok &= read_is("text/plain", 100U, 0, "hi");
	clock_own = 0;
	window_end();
	return ok;
}

/* The program's own drag, the window's or another window's: its data is copied, and nothing is asked. */
static int
case_read_own(void)
{
	static const struct drop_type types[] = {
		{ "text/html", "<i>own</i>" },
		{ "text/plain", "own" }
	};
	static struct kl_window other;
	static struct kl_app app;
	struct kl_window *owner;
	unsigned before;
	unsigned after;
	unsigned index;
	int pass;
	int ok;

	ok = 1;
	for (pass = 0; pass < 2; pass++) {
		window_begin();
		memset(&other, 0, sizeof(other));
		memset(&app, 0, sizeof(app));

		/* The window's drag, then another window's of the same program. */
		if (pass == 1) {
			app.windows = &window;
			window.app = &app;
			window.app_next = &other;
		}
		drag_in(types, 2U);
		owner = &window;
		if (pass == 1)
			owner = &other;
		owner->drag_source = (struct wl_data_source *)&source_token;
		for (index = 0U; index < 2U; index++) {
			owner->drag_types[index] = strdup(types[index].name);
			owner->drag_data[index] = strdup(types[index].payload);
			owner->drag_lengths[index] = strlen(types[index].payload);
		}
		owner->drag_count = 2U;
		clipboard_drop(&window.own_data, NULL);

		before = open_descriptors();
		ok &= read_is("text/html", 100U, 0, "<i>own</i>");
		ok &= read_is("text/plain", 3U, 0, "own");
		ok &= read_is("text/plain", 2U, E2BIG, NULL);
		after = open_descriptors();
		ok &= expect(after == before, "no descriptor is left open");
		ok &= expect(receive_count == 0U, "the source is not asked");

		/* The other window's copies are the test's to free. */
		clipboard_drag_free(&other);
		window.app = NULL;
		window_end();
	}
	return ok;
}
