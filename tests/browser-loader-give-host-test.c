/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of a live request given to another client of its loader
 * (net_request_give): given from its own progress callback, while the new
 * client's thread dispatches, it goes on there and the old client may be
 * closed; an ended one is refused (EALREADY) and stays; a callback that is
 * not told of progress is refused (EINVAL).  One given to be streamed, whose
 * new client takes nothing for two seconds, is held back without the
 * loader's memory growing past what a held request keeps, then comes whole
 * (by its length and in chunks) and ends with no body.  With a URL of a
 * stream of the same bytes and a CA file as arguments, only the streamed case
 * runs against it (the HTTP/2 download test serves it).
 */

#include "net/net.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* The longest the whole test takes: one that never ends dies of the alarm. */
#define TEST_LIMIT_SECONDS	120U

/* The streamed body: its bytes, the pause its new client makes, and the most the process may grow meanwhile. */
#define TEST_STREAM_BYTES	((size_t)200U * 1024U * 1024U)
#define TEST_STREAM_PAUSE_MS	2000
#define TEST_STREAM_GROWTH_KB	(80L * 1024L)

/* The long body: its pieces, the bytes of each, and the pause between them. */
#define TEST_PIECES		3U
#define TEST_PIECE_BYTES	100000U
#define TEST_PIECE_MS		150

/* What a client's callbacks saw of one request. */
struct test_take {
	struct net_loader_client *other;
	struct wb_buffer bytes;
	struct net_request *request;
	int given;
	int give_error;
	int old_done;
	int new_done;
	int error;
	int body_bytes_bad;
};

/* What a streamed request brought: its bytes counted and checked as they come, none kept. */
struct test_stream {
	struct net_loader_client *other;
	size_t length;
	size_t body_length;
	int given;
	int give_error;
	int done;
	int error;
	int bad;
};

/* How many rounds of dispatch (some milliseconds apart) a case waits at most. */
#define TEST_ROUNDS		2000

static void test_notify(void *context);
static void test_old_progress(void *context, struct net_request *request);
static void test_old_done(void *context, struct net_request *request);
static void test_new_progress(void *context, struct net_request *request);
static void test_new_done(void *context, struct net_request *request);
static void test_append(struct test_take *take, const unsigned char *bytes, size_t length);
static void *test_dispatch(void *context);
static void *test_serve(void *context);
static void *test_connection(void *context);
static void test_send(int connection, const char *text, size_t length);
static void test_sleep_ms(long ms);
static unsigned char test_byte(size_t index);
static int test_given(struct net_loader *loader, const char *url);
static int test_ended(struct net_loader *loader, const char *url);
static int test_refused(struct net_loader *loader, const char *url);
static int test_streamed(struct net_loader *loader, const char *url, const char *label);
static void test_stream_give(void *context, struct net_request *request);
static void test_stream_progress(void *context, struct net_request *request);
static void test_stream_done(void *context, struct net_request *request);
static void test_stream_check(struct test_stream *stream, const unsigned char *bytes, size_t length);
static long test_resident_kb(void);

/* Runs the cases against a server of its own, or the streamed one against the URL given. */
int
main(
	int argc,
	char **argv)
{
	struct sockaddr_in address;
	struct net_loader *loader;
	socklen_t length;
	pthread_t server;
	char slow[64];
	char small[64];
	char big[64];
	char chunks[64];
	int listener;
	int failed;
	int error;

	(void)alarm(TEST_LIMIT_SECONDS);

	/* A URL of another server: its CA trusted, then the streamed case alone. */
	if (argc == 3) {
		error = browser_threads_set(browser_threads_posix());
		if (error == 0)
			error = net_tls_add_ca_file(argv[2]);
		if (error == 0)
			error = net_loader_create(test_notify, NULL, &loader);
		if (error != 0) {
			printf("FAIL loader (%s)\n", strerror(error));
			return 1;
		}
		failed = test_streamed(loader, argv[1], "streamed other");
		net_loader_destroy(loader);
		return failed;
	}

	/* The server listens on a port of the system's choosing. */
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	length = sizeof(address);
	listener = socket(AF_INET, SOCK_STREAM, 0);
	if (listener < 0 ||
	    bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
	    listen(listener, 8) != 0 ||
	    getsockname(listener, (struct sockaddr *)&address, &length) != 0 ||
	    pthread_create(&server, NULL, test_serve, &listener) != 0) {
		perror("listen");
		return 1;
	}
	(void)snprintf(slow, sizeof(slow), "http://127.0.0.1:%u/slow", (unsigned)ntohs(address.sin_port));
	(void)snprintf(small, sizeof(small), "http://127.0.0.1:%u/small", (unsigned)ntohs(address.sin_port));
	(void)snprintf(big, sizeof(big), "http://127.0.0.1:%u/big", (unsigned)ntohs(address.sin_port));
	(void)snprintf(chunks, sizeof(chunks), "http://127.0.0.1:%u/chunks", (unsigned)ntohs(address.sin_port));

	/* The engine's threads, and the loader. */
	error = browser_threads_set(browser_threads_posix());
	if (error == 0)
		error = net_loader_create(test_notify, NULL, &loader);
	if (error != 0) {
		printf("FAIL loader (%s)\n", strerror(error));
		return 1;
	}

	/* The cases. */
	failed = test_given(loader, slow);
	failed |= test_ended(loader, small);
	failed |= test_refused(loader, slow);
	failed |= test_streamed(loader, big, "streamed");
	failed |= test_streamed(loader, chunks, "streamed chunks");
	net_loader_destroy(loader);
	return failed;
}

/* The loader's news: the dispatching loops look on their own. */
static void
test_notify(
	void *context)
{
	(void)context;
}

/* The first client's progress: keeps what came, and gives the request to the other client. */
static void
test_old_progress(
	void *context,
	struct net_request *request)
{
	struct test_take *take;
	struct net_progress progress;

	take = context;
	net_progress_init(&progress);
	net_request_take_progress(request, &progress);
	test_append(take, progress.bytes.data, progress.bytes.length);
	net_progress_release(&progress);
	if (take->given || take->other == NULL)
		return;
	take->given = 1;
	take->give_error = net_request_give(request, take->other, test_new_done, test_new_progress, take, 0);
}

/* The first client's end of the request. */
static void
test_old_done(
	void *context,
	struct net_request *request)
{
	struct test_take *take;

	(void)request;
	take = context;
	take->old_done++;
}

/* The other client's progress: keeps what came. */
static void
test_new_progress(
	void *context,
	struct net_request *request)
{
	struct test_take *take;
	struct net_progress progress;

	take = context;
	net_progress_init(&progress);
	net_request_take_progress(request, &progress);
	test_append(take, progress.bytes.data, progress.bytes.length);
	net_progress_release(&progress);
}

/* The other client's end of the request: what was not handed over comes from the body. */
static void
test_new_done(
	void *context,
	struct net_request *request)
{
	struct test_take *take;
	struct wb_buffer body;

	take = context;
	test_new_progress(context, request);
	wb_buffer_init(&body);
	net_request_take_body(request, &body);
	if (body.length < take->bytes.length || memcmp(body.data, take->bytes.data, take->bytes.length) != 0)
		take->body_bytes_bad = 1;
	else
		test_append(take, body.data + take->bytes.length, body.length - take->bytes.length);
	wb_buffer_release(&body);
	take->error = net_request_error(request);
	take->new_done++;
}

/* Keeps bytes of the response. */
static void
test_append(
	struct test_take *take,
	const unsigned char *bytes,
	size_t length)
{
	if (length != 0 && wb_buffer_append(&take->bytes, bytes, length) != 0)
		take->body_bytes_bad = 1;
}

/* The other client's thread: dispatches it until the request it was given ended there. */
static void *
test_dispatch(
	void *context)
{
	struct test_take *take;
	int rounds;

	take = context;
	for (rounds = 0; rounds < TEST_ROUNDS; rounds++) {
		(void)net_loader_client_dispatch_until(take->other, UINT64_MAX);
		if (take->new_done != 0)
			break;
		test_sleep_ms(5);
	}
	return NULL;
}

/* Accepts connections and serves each on a thread of its own. */
static void *
test_serve(
	void *context)
{
	pthread_t thread;
	int *listener;
	int *connection;
	static int connections[64];
	int count;

	listener = context;
	for (count = 0; count < 64; count++) {
		connection = &connections[count];
		*connection = accept(*listener, NULL, NULL);
		if (*connection < 0)
			break;
		if (pthread_create(&thread, NULL, test_connection, connection) == 0)
			(void)pthread_detach(thread);
	}
	return NULL;
}

/* Answers one request: /slow in pieces with pauses, /big and /chunks with the long stream, anything else at once. */
static void *
test_connection(
	void *context)
{
	static const char slow_head[] = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: 300000\r\nConnection: close\r\n\r\n";
	static const char big_head[] = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: 209715200\r\nConnection: close\r\n\r\n";
	static const char chunks_head[] = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
	static const char small_answer[] = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: 10\r\nConnection: close\r\n\r\n0123456789";
	unsigned char piece[TEST_PIECE_BYTES];
	char request[4096];
	char size_line[32];
	size_t take;
	int chunked;
	size_t length;
	size_t index;
	size_t at;
	ssize_t got;
	int *connection;

	connection = context;
	length = 0;
	while (length < sizeof(request) - 1) {
		got = recv(*connection, request + length, sizeof(request) - 1 - length, 0);
		if (got <= 0)
			break;
		length += (size_t)got;
		request[length] = '\0';
		if (strstr(request, "\r\n\r\n") != NULL)
			break;
	}
	request[length] = '\0';
	chunked = strncmp(request, "GET /chunks", 11) == 0;
	if (chunked || strncmp(request, "GET /big", 8) == 0) {
		if (chunked)
			test_send(*connection, chunks_head, sizeof(chunks_head) - 1);
		else
			test_send(*connection, big_head, sizeof(big_head) - 1);
		for (at = 0; at < TEST_STREAM_BYTES; at += take) {
			take = TEST_STREAM_BYTES - at;
			if (take > sizeof(piece))
				take = sizeof(piece);
			for (index = 0; index < take; index++)
				piece[index] = test_byte(at + index);
			if (chunked) {
				(void)snprintf(size_line, sizeof(size_line), "%zx\r\n", take);
				test_send(*connection, size_line, strlen(size_line));
			}
			test_send(*connection, (const char *)piece, take);
			if (chunked)
				test_send(*connection, "\r\n", 2);
		}
		if (chunked)
			test_send(*connection, "0\r\n\r\n", 5);
	} else if (strncmp(request, "GET /slow", 9) != 0) {
		test_send(*connection, small_answer, sizeof(small_answer) - 1);
	} else {
		test_send(*connection, slow_head, sizeof(slow_head) - 1);
		for (at = 0; at < TEST_PIECES; at++) {
			for (index = 0; index < TEST_PIECE_BYTES; index++)
				piece[index] = test_byte(at * TEST_PIECE_BYTES + index);
			test_sleep_ms(TEST_PIECE_MS);
			test_send(*connection, (const char *)piece, TEST_PIECE_BYTES);
		}
	}
	(void)shutdown(*connection, SHUT_RDWR);
	(void)close(*connection);
	return NULL;
}

/* Sends all of a text, or as much as the other end takes. */
static void
test_send(
	int connection,
	const char *text,
	size_t length)
{
	ssize_t sent;

	while (length != 0) {
		sent = send(connection, text, length, MSG_NOSIGNAL);
		if (sent <= 0)
			return;
		text += sent;
		length -= (size_t)sent;
	}
}

/* Sleeps some milliseconds. */
static void
test_sleep_ms(
	long ms)
{
	struct timespec wait;

	wait.tv_sec = ms / 1000;
	wait.tv_nsec = (ms % 1000) * 1000000L;
	(void)nanosleep(&wait, NULL);
}

/* The byte of the long body at an index. */
static unsigned char
test_byte(
	size_t index)
{
	return (unsigned char)(index * 7U + index / 251U);
}

/* A request given from its first progress callback completes on the other client, whose thread dispatches meanwhile. */
static int
test_given(
	struct net_loader *loader,
	const char *url)
{
	struct net_loader_client *first;
	struct test_take take;
	struct net_request *request;
	pthread_t thread;
	size_t index;
	int rounds;
	int error;
	int same;
	int bad;

	memset(&take, 0, sizeof(take));
	wb_buffer_init(&take.bytes);
	error = net_loader_client_open(loader, test_notify, NULL, &first);
	if (error == 0)
		error = net_loader_client_open(loader, test_notify, NULL, &take.other);
	if (error == 0)
		error = pthread_create(&thread, NULL, test_dispatch, &take);
	if (error == 0)
		error = net_loader_client_send_progress(first, url, NET_FETCH_SCRIPT, NULL, test_old_done, test_old_progress, &take, &request);
	if (error != 0) {
		printf("FAIL given: start (%s)\n", strerror(error));
		return 1;
	}

	/* The first client dispatches until it gave the request away, and is closed. */
	for (rounds = 0; rounds < TEST_ROUNDS && !take.given; rounds++) {
		(void)net_loader_client_dispatch_until(first, UINT64_MAX);
		test_sleep_ms(2);
	}
	same = take.given && net_request_loader(request) == loader;
	net_loader_client_close(first);

	/* The other thread sees it through. */
	(void)pthread_join(thread, NULL);
	net_loader_client_close(take.other);

	/* All of the body, in order, ended without an error, and nothing on the first client. */
	bad = !same || take.give_error != 0 || take.old_done != 0 || take.new_done != 1 || take.error != 0 || take.body_bytes_bad;
	if (take.bytes.length != (size_t)TEST_PIECES * TEST_PIECE_BYTES)
		bad = 1;
	for (index = 0; index < take.bytes.length; index++) {
		if (take.bytes.data[index] != test_byte(index)) {
			bad = 1;
			break;
		}
	}
	printf("%s given: give %d, old done %d, new done %d, error %d, %zu bytes\n", bad ? "FAIL" : "PASS", take.give_error, take.old_done, take.new_done, take.error,
	    take.bytes.length);
	(void)fflush(stdout);
	wb_buffer_release(&take.bytes);
	return bad;
}

/* An ended request is not given: it stays, and its first client is told of its end. */
static int
test_ended(
	struct net_loader *loader,
	const char *url)
{
	struct net_loader_client *first;
	struct net_loader_client *other;
	struct test_take take;
	struct net_request *request;
	int rounds;
	int error;
	int refusal;
	int bad;

	memset(&take, 0, sizeof(take));
	wb_buffer_init(&take.bytes);
	error = net_loader_client_open(loader, test_notify, NULL, &first);
	if (error == 0)
		error = net_loader_client_open(loader, test_notify, NULL, &other);
	if (error == 0)
		error = net_loader_client_send_progress(first, url, NET_FETCH_SCRIPT, NULL, test_old_done, test_old_progress, &take, &request);
	if (error != 0) {
		printf("FAIL ended: start (%s)\n", strerror(error));
		return 1;
	}

	/* The answer ends before anything is dispatched. */
	test_sleep_ms(500);
	refusal = net_request_give(request, other, test_new_done, test_new_progress, &take, 0);
	for (rounds = 0; rounds < TEST_ROUNDS && take.old_done == 0; rounds++) {
		(void)net_loader_client_dispatch_until(first, UINT64_MAX);
		test_sleep_ms(2);
	}
	(void)net_loader_client_dispatch_until(other, UINT64_MAX);
	net_loader_client_close(first);
	net_loader_client_close(other);

	bad = refusal != EALREADY || take.old_done != 1 || take.new_done != 0;
	printf("%s ended: give %d (EALREADY %d), old done %d, new done %d\n", bad ? "FAIL" : "PASS", refusal, EALREADY, take.old_done, take.new_done);
	(void)fflush(stdout);
	wb_buffer_release(&take.bytes);
	return bad;
}

/* A request is not given to a callback that is told of no progress. */
static int
test_refused(
	struct net_loader *loader,
	const char *url)
{
	struct net_loader_client *first;
	struct test_take take;
	struct net_request *request;
	int error;
	int refusal;
	int bad;

	memset(&take, 0, sizeof(take));
	wb_buffer_init(&take.bytes);
	error = net_loader_client_open(loader, test_notify, NULL, &first);
	if (error == 0)
		error = net_loader_client_send_progress(first, url, NET_FETCH_SCRIPT, NULL, test_old_done, test_old_progress, &take, &request);
	if (error != 0) {
		printf("FAIL refused: start (%s)\n", strerror(error));
		return 1;
	}
	refusal = net_request_give(request, first, test_new_done, NULL, &take, 0);
	net_request_cancel(request);
	net_loader_client_close(first);

	bad = refusal != EINVAL;
	printf("%s refused: give %d (EINVAL %d)\n", bad ? "FAIL" : "PASS", refusal, EINVAL);
	(void)fflush(stdout);
	wb_buffer_release(&take.bytes);
	return bad;
}

/*
 * A streamed request given from its first progress callback: its new client takes nothing for a while, during which the
 * process grows by no more than what a held request keeps; then the whole body comes, in order, and the end gives none.
 */
static int
test_streamed(
	struct net_loader *loader,
	const char *url,
	const char *label)
{
	struct net_loader_client *first;
	struct test_stream stream;
	struct net_request *request;
	long before;
	long most;
	long now;
	int rounds;
	int waited;
	int error;
	int bad;

	memset(&stream, 0, sizeof(stream));
	error = net_loader_client_open(loader, test_notify, NULL, &first);
	if (error == 0)
		error = net_loader_client_open(loader, test_notify, NULL, &stream.other);
	before = test_resident_kb();
	if (error == 0)
		error = net_loader_client_send_progress(first, url, NET_FETCH_SCRIPT, NULL, test_old_done, test_stream_give, &stream, &request);
	if (error != 0) {
		printf("FAIL %s: start (%s)\n", label, strerror(error));
		return 1;
	}

	/* The first client gives it away. */
	for (rounds = 0; rounds < TEST_ROUNDS && !stream.given; rounds++) {
		(void)net_loader_client_dispatch_until(first, UINT64_MAX);
		test_sleep_ms(2);
	}

	/* Nothing is taken for a while: the loader holds the request back. */
	most = before;
	for (waited = 0; waited < TEST_STREAM_PAUSE_MS; waited += 50) {
		test_sleep_ms(50);
		now = test_resident_kb();
		if (now > most)
			most = now;
	}

	/* Then all of it is taken. */
	for (rounds = 0; rounds < TEST_ROUNDS * 10 && stream.done == 0; rounds++) {
		(void)net_loader_client_dispatch_until(stream.other, UINT64_MAX);
		test_sleep_ms(1);
	}
	net_loader_client_close(first);
	net_loader_client_close(stream.other);

	bad = stream.give_error != 0 || stream.done != 1 || stream.error != 0 || stream.bad || stream.body_length != 0 || stream.length != TEST_STREAM_BYTES ||
	    most - before > TEST_STREAM_GROWTH_KB;
	printf("%s %s: give %d, done %d, error %d, %zu bytes, body %zu, grew %ld KiB while held\n", bad ? "FAIL" : "PASS", label, stream.give_error, stream.done,
	    stream.error, stream.length, stream.body_length, most - before);
	(void)fflush(stdout);
	return bad;
}

/* The first client's progress of a streamed case: counts what came, and gives the request away to be streamed. */
static void
test_stream_give(
	void *context,
	struct net_request *request)
{
	struct test_stream *stream;

	stream = context;
	test_stream_progress(context, request);
	if (stream->given)
		return;
	stream->given = 1;
	stream->give_error = net_request_give(request, stream->other, test_stream_done, test_stream_progress, stream, 1);
}

/* A streamed case's progress: checks and counts what came. */
static void
test_stream_progress(
	void *context,
	struct net_request *request)
{
	struct net_progress progress;

	net_progress_init(&progress);
	net_request_take_progress(request, &progress);
	test_stream_check(context, progress.bytes.data, progress.bytes.length);
	net_progress_release(&progress);
}

/* A streamed case's end: the last progress, and no body. */
static void
test_stream_done(
	void *context,
	struct net_request *request)
{
	struct test_stream *stream;

	stream = context;
	test_stream_progress(context, request);
	stream->body_length = net_request_response(request)->body.length;
	stream->error = net_request_error(request);
	stream->done++;
}

/* Checks bytes against the stream's own, at where it has come to. */
static void
test_stream_check(
	struct test_stream *stream,
	const unsigned char *bytes,
	size_t length)
{
	size_t index;

	for (index = 0; index < length; index++) {
		if (bytes[index] != test_byte(stream->length + index))
			stream->bad = 1;
	}
	stream->length += length;
}

/* The process's resident memory, in KiB. */
static long
test_resident_kb(void)
{
	FILE *status;
	char line[256];
	long kb;

	status = fopen("/proc/self/status", "r");
	if (status == NULL)
		return 0;
	kb = 0;
	while (fgets(line, sizeof(line), status) != NULL) {
		if (sscanf(line, "VmRSS: %ld", &kb) == 1)
			break;
	}
	(void)fclose(status);
	return kb;
}
