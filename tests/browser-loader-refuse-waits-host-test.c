/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of a client that refuses waits (net_loader_client_refuse_waits)
 * while its thread waits for a request that was made to be called back: the
 * wait ends with ECANCELED though the server never answers, whether the
 * refusal comes before the wait or during it, and ending only the requests
 * made to be waited for (net_loader_client_abort_waited) leaves it waiting.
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

/* The longest the whole test takes: a wait that never ends dies of the alarm. */
#define TEST_LIMIT_SECONDS	20U

/* When, after the wait began, the other thread ends the waited requests, and refuses waits. */
#define TEST_ABORT_MS		100
#define TEST_REFUSE_MS		400

static void test_notify(void *context);
static void test_done(void *context, struct net_request *request);
static void test_sleep_ms(long ms);
static int test_ms_since(const struct timespec *start);
static void *test_refuse(void *context);
static int test_case(struct net_loader *loader, const char *url, int before);

/* Runs both cases against a server that accepts and never answers. */
int
main(void)
{
	struct sockaddr_in address;
	struct net_loader *loader;
	socklen_t length;
	char url[64];
	int listener;
	int failed;
	int error;

	(void)alarm(TEST_LIMIT_SECONDS);

	/* The system completes the connections of a listening socket; nothing reads them. */
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	length = sizeof(address);
	listener = socket(AF_INET, SOCK_STREAM, 0);
	if (listener < 0 ||
	    bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
	    listen(listener, 8) != 0 ||
	    getsockname(listener, (struct sockaddr *)&address, &length) != 0) {
		perror("listen");
		return 1;
	}
	(void)snprintf(url, sizeof(url), "http://127.0.0.1:%u/silent", (unsigned)ntohs(address.sin_port));

	/* The engine's threads, and the loader. */
	error = browser_threads_set(browser_threads_posix());
	if (error == 0)
		error = net_loader_create(test_notify, NULL, &loader);
	if (error != 0) {
		printf("FAIL loader (%s)\n", strerror(error));
		return 1;
	}

	/* Refused before the wait, then during it. */
	failed = test_case(loader, url, 1);
	failed |= test_case(loader, url, 0);
	net_loader_destroy(loader);
	(void)close(listener);
	return failed;
}

/* The loader's news: nothing to do. */
static void
test_notify(
	void *context)
{
	(void)context;
}

/* The end of the request, which nothing dispatches here. */
static void
test_done(
	void *context,
	struct net_request *request)
{
	(void)context;
	(void)request;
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
static int
test_ms_since(
	const struct timespec *start)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int)((now.tv_sec - start->tv_sec) * 1000 + (now.tv_nsec - start->tv_nsec) / 1000000L);
}

/* The other thread: ends the requests made to be waited for, then refuses waits. */
static void *
test_refuse(
	void *context)
{
	struct net_loader_client *client;

	client = context;
	test_sleep_ms(TEST_ABORT_MS);
	net_loader_client_abort_waited(client);
	test_sleep_ms(TEST_REFUSE_MS - TEST_ABORT_MS);
	net_loader_client_refuse_waits(client);
	return NULL;
}

/* One called-back request that its thread waits for, on a client whose waits are refused before or during the wait.  Returns 0 when it passed. */
static int
test_case(
	struct net_loader *loader,
	const char *url,
	int before)
{
	struct net_loader_client *client;
	struct net_request *request;
	struct timespec start;
	pthread_t thread;
	const char *name;
	int error;
	int took;
	int bad;

	name = before ? "refused before the wait" : "refused during the wait";
	error = net_loader_client_open(loader, test_notify, NULL, &client);
	if (error == 0)
		error = net_loader_client_send(client, url, NET_FETCH_SCRIPT, NULL, test_done, NULL, &request);
	if (error != 0) {
		printf("FAIL %s: start (%s)\n", name, strerror(error));
		return 1;
	}

	/* The refusal, from this thread first or from another later. */
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	if (before) {
		net_loader_client_refuse_waits(client);
	} else if (pthread_create(&thread, NULL, test_refuse, client) != 0) {
		printf("FAIL %s: thread\n", name);
		return 1;
	}
	error = net_request_wait(request);
	took = test_ms_since(&start);
	if (!before)
		(void)pthread_join(thread, NULL);

	/* It ended as an aborted one, and not when only the requests made to be waited for were ended. */
	bad = error != ECANCELED;
	if (!before && took < (TEST_ABORT_MS + TEST_REFUSE_MS) / 2)
		bad = 1;
	printf("%s %s: error %d after %d ms\n", bad ? "FAIL" : "PASS", name, error, took);
	(void)fflush(stdout);
	net_request_cancel(request);
	net_loader_client_close(client);
	return bad;
}
