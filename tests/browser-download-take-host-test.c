/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the downloads taking a response still coming
 * (wb_downloads_take) and the loader of a view that goes
 * (wb_downloads_keep_loader): a loader with no download is left to the
 * caller; one with a download is kept, and the download ends whole without
 * the caller; closing the downloads while a server says nothing cancels
 * quickly and leaves no file.
 */

#include "net/net.h"
#include "storage/download.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The longest the whole test takes: one that never ends dies of the alarm. */
#define TEST_LIMIT_SECONDS	30U

/* How many rounds, some milliseconds apart, a case waits at most. */
#define TEST_ROUNDS		2000

/* The body the server announces, and what it sends before it says nothing. */
#define TEST_BODY_BYTES		200000U
#define TEST_PART_BYTES		10000U

/* What the progress callback of the first client does with one request. */
struct test_take {
	struct wb_downloads *downloads;
	const char *url;
	struct wb_buffer first;
	int taken;
	int error;
	int done;
};

static void test_notify(void *context);
static void test_progress(void *context, struct net_request *request);
static void test_done(void *context, struct net_request *request);
static void *test_serve(void *context);
static void *test_connection(void *context);
static void test_send(int connection, const char *text, size_t length);
static void test_sleep_ms(long ms);
static long test_ms_since(const struct timespec *start);
static int test_entries(const char *folder, const char *name, long *size);
static int test_start(struct test_take *take, struct net_loader **loader, struct wb_downloads **downloads, const char *folder, const char *url);
static int test_unused(const char *folder);
static int test_kept(const char *folder, const char *url);
static int test_closed(const char *folder, const char *url);

/* Runs the cases against a server of its own, each in its own folder under the work folder. */
int
main(
	int argc,
	char **argv)
{
	struct sockaddr_in address;
	socklen_t length;
	pthread_t server;
	char whole[64];
	char silent[64];
	char folder[1024];
	int listener;
	int failed;

	(void)alarm(TEST_LIMIT_SECONDS);
	if (argc < 2)
		return 2;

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
	(void)snprintf(whole, sizeof(whole), "http://127.0.0.1:%u/whole.bin", (unsigned)ntohs(address.sin_port));
	(void)snprintf(silent, sizeof(silent), "http://127.0.0.1:%u/silent.bin", (unsigned)ntohs(address.sin_port));
	if (browser_threads_set(browser_threads_posix()) != 0)
		return 1;

	/* The cases. */
	(void)snprintf(folder, sizeof(folder), "%s/unused", argv[1]);
	failed = test_unused(folder);
	(void)snprintf(folder, sizeof(folder), "%s/kept-%ld", argv[1], (long)getpid());
	(void)mkdir(folder, 0700);
	failed |= test_kept(folder, whole);
	(void)snprintf(folder, sizeof(folder), "%s/closed-%ld", argv[1], (long)getpid());
	(void)mkdir(folder, 0700);
	failed |= test_closed(folder, silent);
	return failed;
}

/* The loader's news: the dispatching loops look on their own. */
static void
test_notify(
	void *context)
{
	(void)context;
}

/* The first client's progress: keeps what came, and gives the request to the downloads. */
static void
test_progress(
	void *context,
	struct net_request *request)
{
	struct wb_download_source source;
	struct test_take *take;
	struct net_progress progress;

	take = context;
	net_progress_init(&progress);
	net_request_take_progress(request, &progress);
	if (progress.bytes.length != 0 && wb_buffer_append(&take->first, progress.bytes.data, progress.bytes.length) != 0)
		take->error = ENOMEM;
	net_progress_release(&progress);
	if (take->taken)
		return;
	memset(&source, 0, sizeof(source));
	source.url = take->url;
	source.type = "application/octet-stream";
	source.type_length = strlen(source.type);
	take->error = wb_downloads_take(take->downloads, &source, request, &take->first, TEST_BODY_BYTES);
	take->taken = 1;
}

/* The first client's end of the request, which must not come once it was taken. */
static void
test_done(
	void *context,
	struct net_request *request)
{
	struct test_take *take;

	(void)request;
	take = context;
	take->done++;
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

/* Answers one request: the whole body in two parts, or a part of it and then nothing. */
static void *
test_connection(
	void *context)
{
	static const char head[] = "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: 200000\r\nConnection: close\r\n\r\n";
	static char body[TEST_BODY_BYTES];
	char request[4096];
	size_t length;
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
	test_send(*connection, head, sizeof(head) - 1);
	test_send(*connection, body, TEST_PART_BYTES);
	if (strncmp(request, "GET /whole", 10) == 0) {
		test_sleep_ms(300);
		test_send(*connection, body, TEST_BODY_BYTES - TEST_PART_BYTES);
	} else {
		test_sleep_ms(60000);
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

/* The milliseconds since a time. */
static long
test_ms_since(
	const struct timespec *start)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long)((now.tv_sec - start->tv_sec) * 1000 + (now.tv_nsec - start->tv_nsec) / 1000000L);
}

/* How many files a folder holds; size receives that of the named one, or -1. */
static int
test_entries(
	const char *folder,
	const char *name,
	long *size)
{
	struct dirent *entry;
	struct stat status;
	char path[2048];
	DIR *directory;
	int count;
	int same;

	*size = -1;
	count = 0;
	directory = opendir(folder);
	if (directory == NULL)
		return 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		count++;
		same = strcmp(entry->d_name, name);
		(void)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		if (same == 0 && stat(path, &status) == 0)
			*size = (long)status.st_size;
	}
	(void)closedir(directory);
	return count;
}

/* Starts a request on a new loader and dispatches it until the downloads took it. */
static int
test_start(
	struct test_take *take,
	struct net_loader **loader,
	struct wb_downloads **downloads,
	const char *folder,
	const char *url)
{
	struct net_request *request;
	int rounds;
	int error;

	memset(take, 0, sizeof(*take));
	wb_buffer_init(&take->first);
	take->url = url;
	error = wb_downloads_open(folder, NULL, NULL, downloads);
	if (error == 0)
		error = net_loader_create(test_notify, NULL, loader);
	if (error != 0)
		return error;
	take->downloads = *downloads;
	error = net_loader_client_send_progress(net_loader_own_client(*loader), url, NET_FETCH_DOCUMENT, NULL, test_done, test_progress, take, &request);
	if (error != 0)
		return error;
	for (rounds = 0; rounds < TEST_ROUNDS && !take->taken; rounds++) {
		net_loader_dispatch(*loader);
		test_sleep_ms(2);
	}
	wb_buffer_release(&take->first);
	if (!take->taken)
		return ETIMEDOUT;
	return take->error;
}

/* A loader no download goes on stays the caller's. */
static int
test_unused(
	const char *folder)
{
	struct wb_downloads *downloads;
	struct net_loader *loader;
	int kept;
	int error;
	int bad;

	error = wb_downloads_open(folder, NULL, NULL, &downloads);
	if (error == 0)
		error = net_loader_create(test_notify, NULL, &loader);
	if (error != 0) {
		printf("FAIL unused: start (%s)\n", strerror(error));
		return 1;
	}
	kept = wb_downloads_keep_loader(downloads, loader);
	if (!kept)
		net_loader_destroy(loader);
	wb_downloads_close(downloads);
	bad = kept != 0;
	printf("%s unused: kept %d\n", bad ? "FAIL" : "PASS", kept);
	(void)fflush(stdout);
	return bad;
}

/* A kept loader's download ends whole after the caller let the loader go. */
static int
test_kept(
	const char *folder,
	const char *url)
{
	struct wb_downloads *downloads;
	struct net_loader *loader;
	struct test_take take;
	long size;
	int rounds;
	int count;
	int kept;
	int error;
	int bad;

	error = test_start(&take, &loader, &downloads, folder, url);
	if (error != 0) {
		printf("FAIL kept: start (%s)\n", strerror(error));
		return 1;
	}
	kept = wb_downloads_keep_loader(downloads, loader);
	count = 0;
	size = -1;
	for (rounds = 0; rounds < TEST_ROUNDS; rounds++) {
		count = test_entries(folder, "whole.bin", &size);
		if (size == (long)TEST_BODY_BYTES)
			break;
		test_sleep_ms(5);
	}
	wb_downloads_close(downloads);
	if (!kept)
		net_loader_destroy(loader);
	bad = kept != 1 || count != 1 || size != (long)TEST_BODY_BYTES || take.done != 0;
	printf("%s kept: kept %d, %d files, %ld bytes, done callbacks %d\n", bad ? "FAIL" : "PASS", kept, count, size, take.done);
	(void)fflush(stdout);
	return bad;
}

/* Closing the downloads while the server says nothing ends quickly, with no file left. */
static int
test_closed(
	const char *folder,
	const char *url)
{
	struct wb_downloads *downloads;
	struct net_loader *loader;
	struct test_take take;
	struct timespec start;
	long size;
	long took;
	int count;
	int before;
	int kept;
	int error;
	int bad;

	error = test_start(&take, &loader, &downloads, folder, url);
	if (error != 0) {
		printf("FAIL closed: start (%s)\n", strerror(error));
		return 1;
	}
	kept = wb_downloads_keep_loader(downloads, loader);
	test_sleep_ms(300);
	before = test_entries(folder, "silent.bin", &size);
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	wb_downloads_close(downloads);
	took = test_ms_since(&start);
	if (!kept)
		net_loader_destroy(loader);
	count = test_entries(folder, "silent.bin", &size);
	bad = kept != 1 || before != 1 || count != 0 || took >= 2000 || take.done != 0;
	printf("%s closed: kept %d, %d files before and %d after, %ld ms\n", bad ? "FAIL" : "PASS", kept, before, count, took);
	(void)fflush(stdout);
	return bad;
}
