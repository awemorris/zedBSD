/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests of ssh-client-session.c's standard output and error streams on
 * real pipes, sockets, a regular file and /dev/null:
 *   - slow reader (1 MiB, 8 KiB every 1 ms): exact content and bounded
 *     per-write duration without blocking;
 *   - unread pipe: EAGAIN leaves the queue intact and does not block,
 *     while a naive 64 KiB blocking write blocks even after poll reports
 *     POLLOUT;
 *   - window accounting via ssh_engine_consumed on partial writes, EAGAIN
 *     and closed readers;
 *   - descriptor flag restoration for a single pipe, a shared 2>&1 pipe,
 *     an already non-blocking pipe, sockets, a regular file and /dev/null;
 *   - non-blocking stderr writes (ssh_client_write_stderr and
 *     ssh_client_log) on a full pipe without truncation;
 *   - broken pipe handling (marks broken, drops remainder and returns its
 *     window);
 *   - 256 MiB transfer to a fast reader in at most 20,000 write calls.
 */

#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>

#include "ssh-client-session.c"

/* The size transferred in the slow-reader check (1 MiB). */
#define TEST_SLOW_BYTES		(1024UL * 1024UL)

/* The bytes the slow reader takes per step (8 KiB). */
#define TEST_SLOW_STEP		8192U

/* The pause the slow reader takes between steps, in milliseconds. */
#define TEST_SLOW_PAUSE_MS	1

/* The longest one non-blocking write call may take, in milliseconds. */
#define TEST_WRITE_LIMIT_MS	50UL

/* The size transferred in the fast-reader write-count check (256 MiB). */
#define TEST_FAST_BYTES		(256UL * 1024UL * 1024UL)

/* The most write calls allowed for the 256 MiB fast-reader transfer. */
#define TEST_FAST_MAX_WRITES	20000UL

/* The chunk added to the queue per step in the fast-reader check. */
#define TEST_FAST_FEED		65536U

/* How many checks ran and how many failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* Total bytes reported back to ssh_engine_consumed since the last reset. */
static unsigned long test_consumed_bytes;

/* How many times ssh_engine_consumed was called since the last reset. */
static unsigned long test_consumed_calls;

static void test_expect(int good, const char *what, unsigned long detail);
static uint64_t test_now_ns(void);
static uint8_t test_pattern_byte(unsigned long offset);
static void test_fill_pattern(uint8_t *buffer, unsigned long start, size_t size);
static int test_wait_child(pid_t child);
static void test_prepare_session(struct client_session *session, struct ssh_client *client);
static void test_slow_reader(void);
static void test_unread_pipe(void);
static void test_blocking_counterfactual(void);
static void test_window_accounting(void);
static void test_flags_and_kinds(const char *work_dir);
static void test_shared_socket_stdin(void);
static void test_stderr_nonblock(void);
static void test_broken_pipe(void);
static void test_fast_write_count(void);

/*
 * Stubs for collaborators linked outside ssh-client-session.c.
 *
 * Only ssh_engine_consumed observes real calls from client_write_stream
 * and client_take_data; the remaining stubs satisfy link references from
 * other functions in ssh-client-session.c that this test does not run.
 */
void
ssh_wipe(
	void *memory,
	size_t size)
{
	volatile unsigned char *bytes;
	size_t position;

	/* Writes through a volatile pointer so the stores are not removed. */
	bytes = memory;
	for (position = 0; position < size; position++)
		bytes[position] = 0;
}

void
ssh_engine_consumed(
	struct ssh_engine *engine,
	size_t size)
{
	/* Counts the window returned for bytes written or dropped. */
	(void)engine;
	test_consumed_bytes += (unsigned long)size;
	test_consumed_calls++;
}

int
ssh_client_load_identities(
	struct ssh_client *client,
	struct ssh_client_identities *identities)
{
	/* Unused by stream tests. */
	(void)client;
	memset(identities, 0, sizeof(*identities));
	return 0;
}

void
ssh_client_free_identities(
	struct ssh_client_identities *identities)
{
	/* Unused by stream tests. */
	(void)identities;
}

int
ssh_client_check_host_key(
	struct ssh_client *client,
	const uint8_t *blob,
	size_t size)
{
	/* Unused by stream tests. */
	(void)client;
	(void)blob;
	(void)size;
	return 0;
}

int
ssh_client_answer_password(
	struct ssh_client *client,
	unsigned tries,
	int *sent)
{
	/* Unused by stream tests. */
	(void)client;
	(void)tries;
	*sent = 0;
	return 0;
}

int
ssh_client_answer_passphrase(
	struct ssh_client *client,
	unsigned identity)
{
	/* Unused by stream tests. */
	(void)client;
	(void)identity;
	return 0;
}

int
ssh_client_read_socket(
	struct ssh_client *client)
{
	/* Unused by stream tests. */
	(void)client;
	return 0;
}

int
ssh_client_write_socket(
	struct ssh_client *client)
{
	/* Unused by stream tests. */
	(void)client;
	return 0;
}

int
ssh_client_feed(
	struct ssh_client *client,
	int *fed)
{
	/* Unused by stream tests. */
	(void)client;
	*fed = 0;
	return 0;
}

void
ssh_client_report(
	const struct ssh_client *client,
	int error,
	uint32_t code,
	const char *reason)
{
	/* Unused by stream tests. */
	(void)client;
	(void)error;
	(void)code;
	(void)reason;
}

void
ssh_client_forwards_init(
	struct ssh_client_forwards *forwards,
	struct ssh_client *client)
{
	/* Clears the forwarding table. */
	memset(forwards, 0, sizeof(*forwards));
	forwards->client = client;
}

int
ssh_client_forwards_start(
	struct ssh_client_forwards *forwards)
{
	/* Unused by stream tests. */
	(void)forwards;
	return 0;
}

void
ssh_client_forwards_stop_listening(
	struct ssh_client_forwards *forwards)
{
	/* Unused by stream tests. */
	(void)forwards;
}

int
ssh_client_forwards_event(
	struct ssh_client_forwards *forwards,
	const struct ssh_engine_event *event,
	int *taken)
{
	/* Unused by stream tests. */
	(void)forwards;
	(void)event;
	*taken = 0;
	return 0;
}

void
ssh_client_forwards_pump(
	struct ssh_client_forwards *forwards)
{
	/* Unused by stream tests. */
	(void)forwards;
}

unsigned
ssh_client_forwards_poll(
	struct ssh_client_forwards *forwards,
	struct pollfd *slots,
	unsigned capacity,
	uint64_t now_ms,
	uint64_t *wake_ms)
{
	/* Unused by stream tests. */
	(void)forwards;
	(void)slots;
	(void)capacity;
	(void)now_ms;
	(void)wake_ms;
	return 0;
}

void
ssh_client_forwards_serve(
	struct ssh_client_forwards *forwards,
	const struct pollfd *slots,
	uint64_t now_ms)
{
	/* Unused by stream tests. */
	(void)forwards;
	(void)slots;
	(void)now_ms;
}

int
ssh_client_forwards_draining(
	const struct ssh_client_forwards *forwards)
{
	/* Unused by stream tests. */
	(void)forwards;
	return 0;
}

void
ssh_client_forwards_free(
	struct ssh_client_forwards *forwards)
{
	/* Unused by stream tests. */
	(void)forwards;
}

void
ssh_ttymodes_put(
	const struct termios *settings,
	struct ssh_buf *out)
{
	/* Unused by stream tests. */
	(void)settings;
	(void)out;
}

int
ssh_engine_open(
	const struct ssh_engine_options *options,
	struct ssh_engine **engine)
{
	/* Unused by stream tests. */
	(void)options;
	*engine = NULL;
	return ENOTSUP;
}

int
ssh_engine_tick(
	struct ssh_engine *engine,
	uint64_t now_ms,
	uint64_t *wake_ms)
{
	/* Unused by stream tests. */
	(void)engine;
	(void)now_ms;
	*wake_ms = UINT64_MAX;
	return 0;
}

const uint8_t *
ssh_engine_output(
	const struct ssh_engine *engine,
	size_t *size)
{
	/* Unused by stream tests. */
	(void)engine;
	*size = 0;
	return NULL;
}

int
ssh_engine_identified(
	const struct ssh_engine *engine)
{
	/* Unused by stream tests. */
	(void)engine;
	return 1;
}

int
ssh_engine_next(
	struct ssh_engine *engine,
	struct ssh_engine_event *event)
{
	/* Unused by stream tests. */
	(void)engine;
	(void)event;
	return EAGAIN;
}

int
ssh_engine_host_answer(
	struct ssh_engine *engine,
	int accept)
{
	/* Unused by stream tests. */
	(void)engine;
	(void)accept;
	return 0;
}

unsigned long
ssh_engine_rekeys(
	const struct ssh_engine *engine)
{
	/* Unused by stream tests. */
	(void)engine;
	return 0;
}

int
ssh_engine_resize(
	struct ssh_engine *engine,
	unsigned columns,
	unsigned rows,
	unsigned width,
	unsigned height)
{
	/* Unused by stream tests. */
	(void)engine;
	(void)columns;
	(void)rows;
	(void)width;
	(void)height;
	return 0;
}

int
ssh_engine_write(
	struct ssh_engine *engine,
	const uint8_t *bytes,
	size_t size,
	size_t *written)
{
	/* Unused by stream tests. */
	(void)engine;
	(void)bytes;
	(void)size;
	*written = 0;
	return 0;
}

int
ssh_engine_eof(
	struct ssh_engine *engine)
{
	/* Unused by stream tests. */
	(void)engine;
	return 0;
}

void
ssh_engine_disconnect(
	struct ssh_engine *engine,
	const char *description)
{
	/* Unused by stream tests. */
	(void)engine;
	(void)description;
}

/*
 * Runs every stream test scenario and reports the counts.
 */
int
main(
	int argc,
	char **argv)
{
	struct sigaction ignore;
	const char *work_dir;

	/* Takes the temporary directory from argv[1]. */
	if (argc != 2) {
		fprintf(stderr, "usage: test-stream WORKDIR\n");
		return 2;
	}
	work_dir = argv[1];

	/* Ignores SIGPIPE as ssh itself does, so closed readers return EPIPE. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	sigemptyset(&ignore.sa_mask);
	(void)sigaction(SIGPIPE, &ignore, NULL);

	/* Runs every stream scenario. */
	test_slow_reader();
	test_unread_pipe();
	test_blocking_counterfactual();
	test_window_accounting();
	test_flags_and_kinds(work_dir);
	test_shared_socket_stdin();
	test_stderr_nonblock();
	test_broken_pipe();
	test_fast_write_count();

	/* Reports the totals. */
	printf("test-stream: %lu checks, %lu failures\n", test_checks, test_failures);
	if (test_failures != 0)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Counts one check and prints a failure with its detail number. */
static void
test_expect(
	int good,
	const char *what,
	unsigned long detail)
{
	/* Records the check and prints failures immediately. */
	test_checks++;
	if (!good) {
		test_failures++;
		printf("FAIL: %s (%lu)\n", what, detail);
	}
}

/* Returns a monotonic timestamp in nanoseconds. */
static uint64_t
test_now_ns(void)
{
	struct timespec now;
	int status;

	/* Reads the monotonic clock. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Reports nanoseconds. */
	return (uint64_t)now.tv_sec * (uint64_t)1000000000UL + (uint64_t)now.tv_nsec;
}

/* Computes a deterministic byte for position offset. */
static uint8_t
test_pattern_byte(
	unsigned long offset)
{
	/* Mixes the position into a non-repeating byte pattern. */
	return (uint8_t)(((offset * 131UL) + 17UL) & 0xffUL);
}

/* Fills buffer with size pattern bytes starting at start. */
static void
test_fill_pattern(
	uint8_t *buffer,
	unsigned long start,
	size_t size)
{
	size_t index;

	/* Writes each byte from its absolute stream offset. */
	for (index = 0; index < size; index++)
		buffer[index] = test_pattern_byte(start + (unsigned long)index);
}

/* Waits for a child process and reports 1 if it exited with status 0. */
static int
test_wait_child(
	pid_t child)
{
	int status;
	pid_t ended;

	/* Retries waitpid across signal interruptions. */
	for (;;) {
		ended = waitpid(child, &status, 0);
		if (ended < 0 && errno == EINTR)
			continue;
		break;
	}

	/* Reports whether the child exited normally with status 0. */
	if (ended != child)
		return 0;
	if (!WIFEXITED(status))
		return 0;
	if (WEXITSTATUS(status) != 0)
		return 0;

	/* Succeeded. */
	return 1;
}

/* Clears session and client and resets the consumed-window counters. */
static void
test_prepare_session(
	struct client_session *session,
	struct ssh_client *client)
{
	/* Starts with a clean session pointing at client. */
	memset(client, 0, sizeof(*client));
	memset(session, 0, sizeof(*session));
	session->client = client;
	test_consumed_bytes = 0;
	test_consumed_calls = 0;
}

/*
 * Scenario (a): 1 MiB queued into a real pipe with a slow reader (8 KiB
 * per read, 1 ms pause).  Every byte must match and no single write call
 * may block past 50 ms.
 */
static void
test_slow_reader(void)
{
	struct client_session *session;
	struct ssh_client *client;
	uint8_t *payload;
	uint8_t read_buf[TEST_SLOW_STEP];
	struct pollfd poller;
	int pipe_fds[2];
	int orig_flags;
	int after_flags;
	pid_t child;
	ssize_t got;
	unsigned long offset;
	unsigned long write_calls;
	size_t index;
	uint64_t t0;
	uint64_t t1;
	uint64_t max_ns;
	int ready;
	int child_ok;
	int status;

	/* Allocates the session, client and 1 MiB payload. */
	session = malloc(sizeof(*session));
	client = malloc(sizeof(*client));
	payload = malloc(TEST_SLOW_BYTES);
	test_expect(session != NULL && client != NULL && payload != NULL, "slow reader alloc", 0);
	if (session == NULL || client == NULL || payload == NULL) {
		free(payload);
		free(client);
		free(session);
		return;
	}

	/* Builds the pipe and records its starting flags. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "slow reader pipe", 0);
	if (status != 0) {
		free(payload);
		free(client);
		free(session);
		return;
	}
	orig_flags = fcntl(pipe_fds[1], F_GETFL);
	test_fill_pattern(payload, 0, TEST_SLOW_BYTES);

	/* Forks the slow reader child. */
	child = fork();
	test_expect(child >= 0, "slow reader fork", 0);
	if (child < 0) {
		close(pipe_fds[0]);
		close(pipe_fds[1]);
		free(payload);
		free(client);
		free(session);
		return;
	}

	/* Child reads 8 KiB at a time with 1 ms pauses and verifies every byte. */
	if (child == 0) {
		close(pipe_fds[1]);
		offset = 0;
		for (;;) {
			got = read(pipe_fds[0], read_buf, sizeof(read_buf));
			if (got < 0 && errno == EINTR)
				continue;
			if (got < 0)
				_exit(2);
			if (got == 0)
				break;
			for (index = 0; index < (size_t)got; index++) {
				if (read_buf[index] != test_pattern_byte(offset + (unsigned long)index))
					_exit(3);
			}
			offset += (unsigned long)got;
			(void)poll(NULL, 0, TEST_SLOW_PAUSE_MS);
		}
		close(pipe_fds[0]);
		if (offset != TEST_SLOW_BYTES)
			_exit(4);
		_exit(0);
	}

	/* Parent queues the full 1 MiB and drains it through client_write_stream. */
	close(pipe_fds[0]);
	test_prepare_session(session, client);
	client_stream_init(&session->output, pipe_fds[1]);
	test_expect(session->output.chunk == SSH_CLIENT_NONBLOCK_CHUNK, "slow reader chunk 64 KiB", (unsigned long)session->output.chunk);
	test_expect(session->output.flags_changed == 1, "slow reader flags_changed", (unsigned long)session->output.flags_changed);

	ssh_buf_put_bytes(&session->output.queue, payload, TEST_SLOW_BYTES);
	test_expect(ssh_buf_error(&session->output.queue) == 0, "slow reader queue 1 MiB", 0);

	/* Polls and writes until the queue is empty, timing every write call. */
	max_ns = 0;
	write_calls = 0;
	while (session->output.queue.size > session->output.offset && !session->output.broken) {
		poller.fd = pipe_fds[1];
		poller.events = POLLOUT;
		poller.revents = 0;
		ready = poll(&poller, 1, 5000);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0)
			break;
		t0 = test_now_ns();
		client_write_stream(session, &session->output);
		t1 = test_now_ns();
		if (t1 > t0 && (t1 - t0) > max_ns)
			max_ns = t1 - t0;
		write_calls++;
	}

	/* Restores flags, closes the write end and waits for the reader to verify the bytes. */
	client_session_finish(session);
	after_flags = fcntl(pipe_fds[1], F_GETFL);
	close(pipe_fds[1]);
	child_ok = test_wait_child(child);

	/* Verifies content, non-blocking write latency, window accounting and restored flags. */
	test_expect(child_ok == 1, "slow reader content match", 0);
	test_expect(session->output.broken == 0, "slow reader not broken", 0);
	test_expect(session->output.queue.size == 0 && session->output.offset == 0, "slow reader queue empty", (unsigned long)session->output.queue.size);
	test_expect(test_consumed_bytes == TEST_SLOW_BYTES, "slow reader consumed 1 MiB", test_consumed_bytes);
	test_expect(max_ns <= (uint64_t)TEST_WRITE_LIMIT_MS * (uint64_t)1000000UL, "slow reader max write <= 50 ms", (unsigned long)(max_ns / (uint64_t)1000000UL));
	test_expect(after_flags == orig_flags, "slow reader flags restored", (unsigned long)after_flags);
	printf("slow-reader: bytes=%lu writes=%lu max_write_us=%lu\n",
	       (unsigned long)TEST_SLOW_BYTES,
	       write_calls,
	       (unsigned long)(max_ns / (uint64_t)1000UL));

	/* Frees the buffers. */
	free(payload);
	free(client);
	free(session);
}

/*
 * Scenario (b1): unread pipe hits EAGAIN, leaves the remaining queue
 * intact and returns without blocking.
 */
static void
test_unread_pipe(void)
{
	struct client_session *session;
	struct ssh_client *client;
	uint8_t *payload;
	int pipe_fds[2];
	int orig_flags;
	int after_flags;
	size_t total_size;
	size_t before;
	size_t after;
	size_t remaining;
	unsigned tries;
	uint64_t t0;
	uint64_t t1;
	int status;

	/* Allocates the session, client and 512 KiB payload (larger than a pipe buffer). */
	total_size = 512U * 1024U;
	session = malloc(sizeof(*session));
	client = malloc(sizeof(*client));
	payload = malloc(total_size);
	test_expect(session != NULL && client != NULL && payload != NULL, "unread pipe alloc", 0);
	if (session == NULL || client == NULL || payload == NULL) {
		free(payload);
		free(client);
		free(session);
		return;
	}

	/* Builds a pipe whose read end stays open and unread. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "unread pipe create", 0);
	if (status != 0) {
		free(payload);
		free(client);
		free(session);
		return;
	}
	orig_flags = fcntl(pipe_fds[1], F_GETFL);
	memset(payload, 'A', total_size);

	/* Initializes the stream and fills the pipe until EAGAIN stops progress. */
	test_prepare_session(session, client);
	client_stream_init(&session->output, pipe_fds[1]);
	ssh_buf_put_bytes(&session->output.queue, payload, total_size);
	for (tries = 0; tries < 64U; tries++) {
		before = session->output.queue.size - session->output.offset;
		client_write_stream(session, &session->output);
		after = session->output.queue.size - session->output.offset;
		if (after == before)
			break;
	}

	/* Confirms data still waits in the queue and one more write returns EAGAIN promptly. */
	remaining = session->output.queue.size - session->output.offset;
	test_expect(remaining > 0 && remaining < total_size, "unread pipe partially drained", (unsigned long)remaining);
	t0 = test_now_ns();
	client_write_stream(session, &session->output);
	t1 = test_now_ns();
	test_expect((t1 - t0) <= (uint64_t)TEST_WRITE_LIMIT_MS * (uint64_t)1000000UL, "unread pipe EAGAIN non-blocking", (unsigned long)((t1 - t0) / (uint64_t)1000000UL));
	test_expect(session->output.queue.size - session->output.offset == remaining, "unread pipe queue preserved", (unsigned long)(session->output.queue.size - session->output.offset));
	test_expect(session->output.broken == 0, "unread pipe not broken", 0);
	test_expect(test_consumed_bytes == (unsigned long)(total_size - remaining), "unread pipe consumed written bytes", test_consumed_bytes);

	/* Restores flags and closes both ends. */
	client_session_finish(session);
	after_flags = fcntl(pipe_fds[1], F_GETFL);
	test_expect(after_flags == orig_flags, "unread pipe flags restored", (unsigned long)after_flags);
	close(pipe_fds[0]);
	close(pipe_fds[1]);
	free(payload);
	free(client);
	free(session);
}

/*
 * Scenario (b2): proves that raising chunk to 64 KiB without O_NONBLOCK
 * blocks inside client_write_stream even after poll reports POLLOUT.
 */
static void
test_blocking_counterfactual(void)
{
	struct client_session *session;
	struct ssh_client *client;
	uint8_t fill_chunk[4096];
	struct pollfd poller;
	int pipe_fds[2];
	int orig_flags;
	int wstatus;
	ssize_t count;
	pid_t child;
	pid_t waited;
	unsigned step;
	int blocked;
	int ready;
	int status;

	/* Builds a blocking pipe, fills it completely, then frees exactly 4 KiB. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "counterfactual pipe", 0);
	if (status != 0)
		return;
	orig_flags = fcntl(pipe_fds[1], F_GETFL);
	(void)fcntl(pipe_fds[1], F_SETFL, orig_flags | O_NONBLOCK);
	memset(fill_chunk, 'B', sizeof(fill_chunk));
	for (;;) {
		count = write(pipe_fds[1], fill_chunk, sizeof(fill_chunk));
		if (count <= 0)
			break;
	}
	(void)fcntl(pipe_fds[1], F_SETFL, orig_flags);
	count = read(pipe_fds[0], fill_chunk, sizeof(fill_chunk));
	test_expect(count == (ssize_t)sizeof(fill_chunk), "counterfactual free 4 KiB", (unsigned long)count);

	/* Verifies poll now reports POLLOUT on the pipe despite less than 64 KiB free. */
	poller.fd = pipe_fds[1];
	poller.events = POLLOUT;
	poller.revents = 0;
	ready = poll(&poller, 1, 0);
	test_expect(ready == 1 && (poller.revents & POLLOUT) != 0, "counterfactual poll reports POLLOUT", (unsigned long)poller.revents);

	/* Forks a child that calls client_write_stream with chunk=64 KiB on the blocking fd. */
	child = fork();
	test_expect(child >= 0, "counterfactual fork", 0);
	if (child < 0) {
		close(pipe_fds[0]);
		close(pipe_fds[1]);
		return;
	}

	/* Child runs the naive 64 KiB blocking write, which must hang until killed. */
	if (child == 0) {
		close(pipe_fds[0]);
		session = malloc(sizeof(*session));
		client = malloc(sizeof(*client));
		if (session == NULL || client == NULL)
			_exit(2);
		test_prepare_session(session, client);
		ssh_buf_init(&session->output.queue, SSH_CLIENT_STREAM_MAX, 1);
		session->output.descriptor = pipe_fds[1];
		session->output.chunk = SSH_CLIENT_NONBLOCK_CHUNK;
		for (step = 0; step < 16U; step++)
			ssh_buf_put_bytes(&session->output.queue, fill_chunk, sizeof(fill_chunk));
		client_write_stream(session, &session->output);
		_exit(0);
	}

	/* Parent waits 250 ms; the child must still be blocked in write(). */
	close(pipe_fds[1]);
	blocked = 1;
	for (step = 0; step < 25U; step++) {
		waited = waitpid(child, &wstatus, WNOHANG);
		if (waited == child) {
			blocked = 0;
			break;
		}
		(void)poll(NULL, 0, 10);
	}

	/* Kills and reaps the blocked child. */
	if (blocked) {
		(void)kill(child, SIGKILL);
		for (;;) {
			waited = waitpid(child, &wstatus, 0);
			if (waited < 0 && errno == EINTR)
				continue;
			break;
		}
	}
	close(pipe_fds[0]);

	/* Proves the naive 64 KiB blocking variant indeed blocked. */
	test_expect(blocked == 1, "naive 64 KiB without O_NONBLOCK blocks", (unsigned long)blocked);
	printf("counterfactual: naive 64 KiB without O_NONBLOCK blocked=%d\n", blocked);
}

/*
 * Scenario (c): ssh_engine_consumed is called with the exact byte count
 * written on each partial and final write.
 */
static void
test_window_accounting(void)
{
	struct client_session *session;
	struct ssh_client *client;
	uint8_t data[100000];
	uint8_t sink[12345];
	int pipe_fds[2];
	size_t before;
	size_t after;
	unsigned long written_total;
	unsigned long read_total;
	ssize_t got;
	int status;

	/* Allocates session and client. */
	session = malloc(sizeof(*session));
	client = malloc(sizeof(*client));
	test_expect(session != NULL && client != NULL, "window alloc", 0);
	if (session == NULL || client == NULL) {
		free(client);
		free(session);
		return;
	}

	/* Opens a pipe and queues 100,000 bytes. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "window pipe", 0);
	if (status != 0) {
		free(client);
		free(session);
		return;
	}
	memset(data, 'W', sizeof(data));
	test_prepare_session(session, client);
	client_stream_init(&session->output, pipe_fds[1]);
	ssh_buf_put_bytes(&session->output.queue, data, sizeof(data));

	/* Writes in steps while reading odd-sized chunks, verifying window return after every step. */
	written_total = 0;
	read_total = 0;
	while (session->output.queue.size > session->output.offset) {
		before = session->output.queue.size - session->output.offset;
		client_write_stream(session, &session->output);
		after = session->output.queue.size - session->output.offset;
		written_total += (unsigned long)(before - after);
		test_expect(test_consumed_bytes == written_total, "window matches written bytes", test_consumed_bytes);

		/* Reads one odd-sized chunk whenever anything remains queued. */
		if (after > 0) {
			got = read(pipe_fds[0], sink, sizeof(sink));
			if (got > 0)
				read_total += (unsigned long)got;
		}
	}

	/* Drains the pipe completely and checks both totals. */
	client_session_finish(session);
	close(pipe_fds[1]);
	for (;;) {
		got = read(pipe_fds[0], sink, sizeof(sink));
		if (got <= 0)
			break;
		read_total += (unsigned long)got;
	}
	close(pipe_fds[0]);
	test_expect(written_total == sizeof(data), "window wrote all bytes", written_total);
	test_expect(test_consumed_bytes == sizeof(data), "window consumed all bytes", test_consumed_bytes);
	test_expect(read_total == sizeof(data), "window reader received all bytes", read_total);

	/* Frees allocations. */
	free(client);
	free(session);
}

/*
 * Scenario (d): verifies flag save/restore for a single pipe, a shared
 * 2>&1 pipe, an already non-blocking pipe, sockets, a regular file and
 * /dev/null.
 */
static void
test_flags_and_kinds(
	const char *work_dir)
{
	struct client_session *session;
	struct ssh_client *client;
	char file_path[512];
	int pipe_fds[2];
	int sock_fds[2];
	int dup_fd;
	int file_fd;
	int null_fd;
	int orig_flags;
	int mid_flags;
	int after_flags;
	int status;

	/* Allocates session and client. */
	session = malloc(sizeof(*session));
	client = malloc(sizeof(*client));
	test_expect(session != NULL && client != NULL, "flags alloc", 0);
	if (session == NULL || client == NULL) {
		free(client);
		free(session);
		return;
	}

	/* (d1) Single blocking pipe: O_NONBLOCK set then restored. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "d1 pipe", 0);
	if (status == 0) {
		orig_flags = fcntl(pipe_fds[1], F_GETFL);
		test_expect((orig_flags & O_NONBLOCK) == 0, "d1 starts blocking", (unsigned long)orig_flags);
		test_prepare_session(session, client);
		client_stream_init(&session->output, pipe_fds[1]);
		mid_flags = fcntl(pipe_fds[1], F_GETFL);
		test_expect((mid_flags & O_NONBLOCK) != 0, "d1 O_NONBLOCK added", (unsigned long)mid_flags);
		test_expect(session->output.chunk == SSH_CLIENT_NONBLOCK_CHUNK, "d1 chunk 64 KiB", (unsigned long)session->output.chunk);
		client_session_finish(session);
		after_flags = fcntl(pipe_fds[1], F_GETFL);
		test_expect(after_flags == orig_flags, "d1 flags restored", (unsigned long)after_flags);
		close(pipe_fds[0]);
		close(pipe_fds[1]);
	}

	/* (d2) Shared 2>&1 blocking pipe: output saves original, error sees O_NONBLOCK, finish restores original. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "d2 pipe", 0);
	if (status == 0) {
		dup_fd = dup(pipe_fds[1]);
		test_expect(dup_fd >= 0, "d2 dup", 0);
		if (dup_fd >= 0) {
			orig_flags = fcntl(pipe_fds[1], F_GETFL);
			test_prepare_session(session, client);
			client_stream_init(&session->output, pipe_fds[1]);
			client_stream_init(&session->error, dup_fd);
			test_expect(session->output.chunk == SSH_CLIENT_NONBLOCK_CHUNK, "d2 output chunk 64 KiB", (unsigned long)session->output.chunk);
			test_expect(session->error.chunk == SSH_CLIENT_NONBLOCK_CHUNK, "d2 error chunk 64 KiB", (unsigned long)session->error.chunk);
			test_expect(session->output.flags_changed == 1, "d2 output changed flags", (unsigned long)session->output.flags_changed);
			test_expect(session->error.flags_changed == 0, "d2 error did not re-change flags", (unsigned long)session->error.flags_changed);
			client_session_finish(session);
			after_flags = fcntl(pipe_fds[1], F_GETFL);
			test_expect(after_flags == orig_flags, "d2 output flags restored", (unsigned long)after_flags);
			after_flags = fcntl(dup_fd, F_GETFL);
			test_expect(after_flags == orig_flags, "d2 error flags restored", (unsigned long)after_flags);
			close(dup_fd);
		}
		close(pipe_fds[0]);
		close(pipe_fds[1]);
	}

	/* (d2b) Verifies LIFO restoration order explicitly even when both streams marked changed on shared fd. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "d2b pipe", 0);
	if (status == 0) {
		dup_fd = dup(pipe_fds[1]);
		test_expect(dup_fd >= 0, "d2b dup", 0);
		if (dup_fd >= 0) {
			orig_flags = fcntl(pipe_fds[1], F_GETFL);
			test_prepare_session(session, client);
			client_stream_init(&session->output, pipe_fds[1]);
			client_stream_init(&session->error, dup_fd);
			session->error.saved_flags = orig_flags | O_NONBLOCK;
			session->error.flags_changed = 1;
			client_session_finish(session);
			after_flags = fcntl(pipe_fds[1], F_GETFL);
			test_expect(after_flags == orig_flags, "d2b LIFO restores output last", (unsigned long)after_flags);
			close(dup_fd);
		}
		close(pipe_fds[0]);
		close(pipe_fds[1]);
	}

	/* (d3) Already O_NONBLOCK pipe: chunk 64 KiB, flags left untouched at end. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "d3 pipe", 0);
	if (status == 0) {
		orig_flags = fcntl(pipe_fds[1], F_GETFL);
		(void)fcntl(pipe_fds[1], F_SETFL, orig_flags | O_NONBLOCK);
		orig_flags = fcntl(pipe_fds[1], F_GETFL);
		test_prepare_session(session, client);
		client_stream_init(&session->output, pipe_fds[1]);
		test_expect(session->output.chunk == SSH_CLIENT_NONBLOCK_CHUNK, "d3 chunk 64 KiB", (unsigned long)session->output.chunk);
		test_expect(session->output.flags_changed == 0, "d3 flags_changed 0", (unsigned long)session->output.flags_changed);
		client_session_finish(session);
		after_flags = fcntl(pipe_fds[1], F_GETFL);
		test_expect(after_flags == orig_flags && (after_flags & O_NONBLOCK) != 0, "d3 keeps O_NONBLOCK", (unsigned long)after_flags);
		close(pipe_fds[0]);
		close(pipe_fds[1]);
	}

	/* (d4) Socket: blocking socket gets O_NONBLOCK and 64 KiB, then restored. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, sock_fds);
	test_expect(status == 0, "d4 socketpair", 0);
	if (status == 0) {
		orig_flags = fcntl(sock_fds[1], F_GETFL);
		test_prepare_session(session, client);
		client_stream_init(&session->output, sock_fds[1]);
		mid_flags = fcntl(sock_fds[1], F_GETFL);
		test_expect((mid_flags & O_NONBLOCK) != 0, "d4 socket O_NONBLOCK added", (unsigned long)mid_flags);
		test_expect(session->output.chunk == SSH_CLIENT_NONBLOCK_CHUNK, "d4 socket chunk 64 KiB", (unsigned long)session->output.chunk);
		client_session_finish(session);
		after_flags = fcntl(sock_fds[1], F_GETFL);
		test_expect(after_flags == orig_flags, "d4 socket flags restored", (unsigned long)after_flags);
		close(sock_fds[0]);
		close(sock_fds[1]);
	}

	/* (d5) Regular file: 64 KiB without touching O_NONBLOCK. */
	snprintf(file_path, sizeof(file_path), "%s/regular-file", work_dir);
	file_fd = open(file_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	test_expect(file_fd >= 0, "d5 open regular file", 0);
	if (file_fd >= 0) {
		orig_flags = fcntl(file_fd, F_GETFL);
		test_prepare_session(session, client);
		client_stream_init(&session->output, file_fd);
		mid_flags = fcntl(file_fd, F_GETFL);
		test_expect(session->output.chunk == SSH_CLIENT_FILE_CHUNK, "d5 regular file chunk 64 KiB", (unsigned long)session->output.chunk);
		test_expect(session->output.flags_changed == 0, "d5 regular file flags_changed 0", (unsigned long)session->output.flags_changed);
		test_expect(mid_flags == orig_flags, "d5 regular file flags untouched", (unsigned long)mid_flags);
		client_session_finish(session);
		close(file_fd);
	}

	/* (d6) /dev/null (character device): 512 bytes without touching flags. */
	null_fd = open("/dev/null", O_WRONLY);
	test_expect(null_fd >= 0, "d6 open /dev/null", 0);
	if (null_fd >= 0) {
		orig_flags = fcntl(null_fd, F_GETFL);
		test_prepare_session(session, client);
		client_stream_init(&session->output, null_fd);
		mid_flags = fcntl(null_fd, F_GETFL);
		test_expect(session->output.chunk == SSH_CLIENT_STREAM_CHUNK, "d6 /dev/null chunk 512", (unsigned long)session->output.chunk);
		test_expect(session->output.flags_changed == 0, "d6 /dev/null flags_changed 0", (unsigned long)session->output.flags_changed);
		test_expect(mid_flags == orig_flags, "d6 /dev/null flags untouched", (unsigned long)mid_flags);
		client_session_finish(session);
		close(null_fd);
	}

	/* Frees allocations. */
	free(client);
	free(session);
}

/*
 * Verifies that when stdin and stdout share the same socket and
 * client_stream_init adds O_NONBLOCK to stdout, client_read_input treats
 * EAGAIN on stdin as no input yet rather than EOF or blocking.
 */
static void
test_shared_socket_stdin(void)
{
	struct client_session *session;
	struct ssh_client *client;
	int sock_fds[2];
	int saved_stdin;
	int orig_flags;
	int after_flags;
	uint64_t t0;
	uint64_t t1;
	ssize_t wrote;
	int status;

	/* Allocates session and client. */
	session = malloc(sizeof(*session));
	client = malloc(sizeof(*client));
	test_expect(session != NULL && client != NULL, "shared socket alloc", 0);
	if (session == NULL || client == NULL) {
		free(client);
		free(session);
		return;
	}

	/* Opens a socketpair and wires STDIN_FILENO to the same descriptor as stdout. */
	status = socketpair(AF_UNIX, SOCK_STREAM, 0, sock_fds);
	test_expect(status == 0, "shared socket pair", 0);
	if (status != 0) {
		free(client);
		free(session);
		return;
	}
	orig_flags = fcntl(sock_fds[1], F_GETFL);
	saved_stdin = dup(STDIN_FILENO);
	(void)dup2(sock_fds[1], STDIN_FILENO);

	/* Initializes the output stream on the shared socket so O_NONBLOCK applies to both ends. */
	test_prepare_session(session, client);
	client_stream_init(&session->output, sock_fds[1]);

	/* Reads from empty non-blocking stdin; must return promptly with input_end still 0. */
	t0 = test_now_ns();
	client_read_input(session);
	t1 = test_now_ns();
	test_expect((t1 - t0) <= (uint64_t)TEST_WRITE_LIMIT_MS * (uint64_t)1000000UL, "shared socket stdin non-blocking", (unsigned long)((t1 - t0) / (uint64_t)1000000UL));
	test_expect(session->input_end == 0, "shared socket stdin EAGAIN not EOF", (unsigned long)session->input_end);
	test_expect(session->input_size == 0, "shared socket stdin empty on EAGAIN", (unsigned long)session->input_size);

	/* Sends bytes from the peer and verifies client_read_input receives them. */
	wrote = write(sock_fds[0], "hello", 5);
	test_expect(wrote == 5, "shared socket peer write", (unsigned long)wrote);
	client_read_input(session);
	test_expect(session->input_end == 0, "shared socket stdin open after data", (unsigned long)session->input_end);
	test_expect(session->input_size == 5 && memcmp(session->input, "hello", 5) == 0, "shared socket stdin data match", (unsigned long)session->input_size);

	/* Restores STDIN_FILENO and stream flags, then closes the sockets. */
	(void)dup2(saved_stdin, STDIN_FILENO);
	close(saved_stdin);
	client_session_finish(session);
	after_flags = fcntl(sock_fds[1], F_GETFL);
	test_expect(after_flags == orig_flags, "shared socket flags restored", (unsigned long)after_flags);
	close(sock_fds[0]);
	close(sock_fds[1]);
	free(client);
	free(session);
}

/*
 * Scenario (d7): verifies ssh_client_write_stderr and ssh_client_log
 * deliver complete banners and long log lines even when STDERR_FILENO is
 * a full non-blocking pipe.
 */
static void
test_stderr_nonblock(void)
{
	struct ssh_client client;
	uint8_t filler[4096];
	uint8_t banner[4096];
	char long_word[1500];
	char expected[8192];
	uint8_t got_buf[4096];
	size_t expected_size;
	size_t fill_bytes;
	size_t total_read;
	size_t matched;
	size_t skip;
	int pipe_fds[2];
	int saved_stderr;
	int flags;
	ssize_t count;
	pid_t child;
	int child_ok;
	int status;

	/* Builds the pipe and redirects STDERR_FILENO to its non-blocking write end. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "stderr pipe", 0);
	if (status != 0)
		return;
	flags = fcntl(pipe_fds[1], F_GETFL);
	(void)fcntl(pipe_fds[1], F_SETFL, flags | O_NONBLOCK);

	/* Fills the pipe completely before writing the banner and log lines. */
	memset(filler, 'F', sizeof(filler));
	fill_bytes = 0;
	for (;;) {
		count = write(pipe_fds[1], filler, sizeof(filler));
		if (count <= 0)
			break;
		fill_bytes += (size_t)count;
	}
	test_expect(fill_bytes > 0, "stderr pipe filled", (unsigned long)fill_bytes);

	/* Prepares a 4096-byte banner, a short log line and a >1024-byte log line. */
	memset(banner, 'B', sizeof(banner));
	memset(long_word, 'L', sizeof(long_word) - 1U);
	long_word[sizeof(long_word) - 1U] = '\0';
	expected_size = 0;
	memcpy(expected + expected_size, banner, sizeof(banner));
	expected_size += sizeof(banner);
	expected_size += (size_t)snprintf(expected + expected_size, sizeof(expected) - expected_size, "short line %d\n", 7);
	expected_size += (size_t)snprintf(expected + expected_size, sizeof(expected) - expected_size, "long %s\n", long_word);

	/* Forks a reader that pauses 30 ms so the writes hit EAGAIN and poll, then checks all bytes. */
	child = fork();
	test_expect(child >= 0, "stderr fork", 0);
	if (child < 0) {
		close(pipe_fds[0]);
		close(pipe_fds[1]);
		return;
	}

	/* Child drains filler then compares every subsequent byte against expected. */
	if (child == 0) {
		close(pipe_fds[1]);
		(void)poll(NULL, 0, 30);
		total_read = 0;
		matched = 0;
		for (;;) {
			count = read(pipe_fds[0], got_buf, sizeof(got_buf));
			if (count < 0 && errno == EINTR)
				continue;
			if (count <= 0)
				break;
			if (total_read + (size_t)count <= fill_bytes) {
				total_read += (size_t)count;
				continue;
			}
			if (total_read < fill_bytes) {
				skip = fill_bytes - total_read;
				if (matched + ((size_t)count - skip) > expected_size)
					_exit(3);
				if (memcmp(got_buf + skip, expected + matched, (size_t)count - skip) != 0)
					_exit(4);
				matched += (size_t)count - skip;
				total_read += (size_t)count;
				continue;
			}
			if (matched + (size_t)count > expected_size)
				_exit(5);
			if (memcmp(got_buf, expected + matched, (size_t)count) != 0)
				_exit(6);
			matched += (size_t)count;
			total_read += (size_t)count;
		}
		close(pipe_fds[0]);
		if (matched != expected_size)
			_exit(7);
		_exit(0);
	}

	/* Parent writes banner and both log lines to the full non-blocking STDERR_FILENO. */
	close(pipe_fds[0]);
	saved_stderr = dup(STDERR_FILENO);
	(void)dup2(pipe_fds[1], STDERR_FILENO);
	close(pipe_fds[1]);

	memset(&client, 0, sizeof(client));
	client.log_level = SSH_CLIENT_LOG_INFO;
	ssh_client_write_stderr(banner, sizeof(banner));
	ssh_client_log(&client, SSH_CLIENT_LOG_INFO, "short line %d", 7);
	ssh_client_log(&client, SSH_CLIENT_LOG_INFO, "long %s", long_word);

	/* Restores STDERR_FILENO, closing the pipe write end so the child sees EOF. */
	(void)dup2(saved_stderr, STDERR_FILENO);
	close(saved_stderr);
	child_ok = test_wait_child(child);
	test_expect(child_ok == 1, "stderr nonblock full delivery", 0);
}

/*
 * Scenario (e): a closed reader sets broken, drops the queued bytes,
 * returns their window, and drops later data while returning its window.
 */
static void
test_broken_pipe(void)
{
	struct client_session *session;
	struct ssh_client *client;
	struct ssh_engine_event event;
	uint8_t chunk[4096];
	int pipe_fds[2];
	size_t queued;
	unsigned step;
	int error;
	int status;

	/* Allocates session and client. */
	session = malloc(sizeof(*session));
	client = malloc(sizeof(*client));
	test_expect(session != NULL && client != NULL, "broken alloc", 0);
	if (session == NULL || client == NULL) {
		free(client);
		free(session);
		return;
	}

	/* Creates a pipe, queues 100 KiB, closes the reader, and writes once. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "broken pipe", 0);
	if (status != 0) {
		free(client);
		free(session);
		return;
	}
	memset(chunk, 'X', sizeof(chunk));
	test_prepare_session(session, client);
	client_stream_init(&session->output, pipe_fds[1]);
	queued = 0;
	for (step = 0; step < 25U; step++) {
		ssh_buf_put_bytes(&session->output.queue, chunk, sizeof(chunk));
		queued += sizeof(chunk);
	}
	close(pipe_fds[0]);

	/* Writing to the closed pipe must mark broken, clear queue and return window. */
	client_write_stream(session, &session->output);
	test_expect(session->output.broken == 1, "broken flag set", (unsigned long)session->output.broken);
	test_expect(session->output.queue.size == 0 && session->output.offset == 0, "broken queue cleared", (unsigned long)session->output.queue.size);
	test_expect(test_consumed_bytes == (unsigned long)queued, "broken returned queued window", test_consumed_bytes);

	/* Further session data for the broken stream is dropped and its window returned immediately. */
	memset(&event, 0, sizeof(event));
	event.kind = SSH_ENGINE_DATA;
	event.stream = 0;
	event.bytes = chunk;
	event.size = sizeof(chunk);
	error = client_take_data(session, &event);
	test_expect(error == 0, "broken take_data succeeds", (unsigned long)error);
	test_expect(session->output.queue.size == 0, "broken take_data drops bytes", (unsigned long)session->output.queue.size);
	test_expect(test_consumed_bytes == (unsigned long)(queued + sizeof(chunk)), "broken take_data returns window", test_consumed_bytes);

	/* Restores flags and frees resources. */
	client_session_finish(session);
	close(pipe_fds[1]);
	free(client);
	free(session);
}

/*
 * Write-count check: transfers 256 MiB to a fast reader and requires at
 * most 20,000 calls to client_write_stream (one write() per call).
 */
static void
test_fast_write_count(void)
{
	struct client_session *session;
	struct ssh_client *client;
	uint8_t chunk[TEST_FAST_FEED];
	struct pollfd poller;
	int pipe_fds[2];
	pid_t child;
	ssize_t got;
	unsigned long fed;
	unsigned long remaining;
	unsigned long write_calls;
	unsigned long read_total;
	size_t queued;
	size_t add;
	int ready;
	int child_ok;
	int status;

	/* Allocates session and client. */
	session = malloc(sizeof(*session));
	client = malloc(sizeof(*client));
	test_expect(session != NULL && client != NULL, "fast write alloc", 0);
	if (session == NULL || client == NULL) {
		free(client);
		free(session);
		return;
	}

	/* Builds the pipe and forks a fast reader. */
	status = pipe(pipe_fds);
	test_expect(status == 0, "fast write pipe", 0);
	if (status != 0) {
		free(client);
		free(session);
		return;
	}
	memset(chunk, 'Z', sizeof(chunk));
	child = fork();
	test_expect(child >= 0, "fast write fork", 0);
	if (child < 0) {
		close(pipe_fds[0]);
		close(pipe_fds[1]);
		free(client);
		free(session);
		return;
	}

	/* Child reads 64 KiB at a time as fast as possible and checks total bytes. */
	if (child == 0) {
		close(pipe_fds[1]);
		read_total = 0;
		for (;;) {
			got = read(pipe_fds[0], chunk, sizeof(chunk));
			if (got < 0 && errno == EINTR)
				continue;
			if (got < 0)
				_exit(2);
			if (got == 0)
				break;
			read_total += (unsigned long)got;
		}
		close(pipe_fds[0]);
		if (read_total != TEST_FAST_BYTES)
			_exit(3);
		_exit(0);
	}

	/* Parent feeds 256 MiB and writes via poll + client_write_stream, counting calls. */
	close(pipe_fds[0]);
	test_prepare_session(session, client);
	client_stream_init(&session->output, pipe_fds[1]);
	fed = 0;
	write_calls = 0;
	while ((fed < TEST_FAST_BYTES || session->output.queue.size > session->output.offset) && !session->output.broken) {
		/* Keeps at least one chunk queued while input bytes remain. */
		queued = session->output.queue.size - session->output.offset;
		while (fed < TEST_FAST_BYTES && queued < SSH_CLIENT_NONBLOCK_CHUNK * 2U) {
			remaining = TEST_FAST_BYTES - fed;
			add = sizeof(chunk);
			if (remaining < (unsigned long)add)
				add = (size_t)remaining;
			ssh_buf_put_bytes(&session->output.queue, chunk, add);
			fed += (unsigned long)add;
			queued += add;
		}

		/* Waits until the pipe is writable and performs one write. */
		poller.fd = pipe_fds[1];
		poller.events = POLLOUT;
		poller.revents = 0;
		ready = poll(&poller, 1, 5000);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0)
			break;
		client_write_stream(session, &session->output);
		write_calls++;
	}

	/* Restores flags, closes write end and verifies byte count and write call count. */
	client_session_finish(session);
	close(pipe_fds[1]);
	child_ok = test_wait_child(child);

	test_expect(child_ok == 1, "fast write reader got 256 MiB", 0);
	test_expect(session->output.broken == 0, "fast write not broken", 0);
	test_expect(test_consumed_bytes == TEST_FAST_BYTES, "fast write consumed 256 MiB", test_consumed_bytes);
	test_expect(write_calls <= TEST_FAST_MAX_WRITES, "fast write calls <= 20000", write_calls);
	printf("fast-write-256m: bytes=%lu writes=%lu\n", (unsigned long)TEST_FAST_BYTES, write_calls);

	/* Frees allocations. */
	free(client);
	free(session);
}
