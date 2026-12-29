/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the watches of a cookie jar (net/cookie.c): who is woken, what
 * the changes after a number say, the ring that drops its oldest, and a second
 * thread that sets cookies while the changes are read.  The jar's storage is a
 * queue that keeps nothing.
 */

#include "net/net.h"
#include "storage/queue.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many failures the checks counted. */
static int failures;

/* The cookies the second thread sets. */
#define THREADED	200

/* One that watches: how often it was woken. */
struct watcher {
	pthread_mutex_t lock;
	int woken;
};

/* The jar and the URL the second thread writes to. */
struct writer {
	struct net_cookie_jar *jar;
	const struct net_url *url;
};

static void check(int ok, const char *what);
static void wake(void *context);
static int woken(struct watcher *watcher);
static void set(struct net_cookie_jar *jar, const struct net_url *url, const char *text);
static void changes(struct net_cookie_jar *jar, const struct net_url *url, uint64_t *since, struct wb_buffer *out);
static int records(const struct wb_buffer *out);
static void *write_cookies(void *argument);

/* The storage queue the jar is opened over: it keeps nothing. */
int
wb_storage_queue_list(
	struct wb_storage_queue *queue,
	unsigned space,
	struct wb_buffer *keys,
	size_t *count)
{
	(void)queue;
	(void)space;
	(void)keys;
	*count = 0;
	return 0;
}

/* Reads nothing. */
int
wb_storage_queue_read(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key,
	struct wb_buffer *record,
	int *found)
{
	(void)queue;
	(void)space;
	(void)key;
	(void)record;
	*found = 0;
	return 0;
}

/* Forgets what is written. */
int
wb_storage_queue_write(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key,
	const void *record,
	size_t length)
{
	(void)queue;
	(void)space;
	(void)key;
	(void)record;
	(void)length;
	return 0;
}

/* Has nothing to remove. */
int
wb_storage_queue_remove(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key)
{
	(void)queue;
	(void)space;
	(void)key;
	return 0;
}

int
main(void)
{
	static struct watcher first = { PTHREAD_MUTEX_INITIALIZER, 0 };
	static struct watcher second = { PTHREAD_MUTEX_INITIALIZER, 0 };
	struct net_cookie_jar *jar;
	struct net_cookie_watch *watch;
	struct net_cookie_watch *other;
	struct net_url url;
	struct wb_buffer out;
	struct writer writer;
	pthread_t thread;
	uint64_t since;
	char text[64];
	const char *address = "http://127.0.0.1/";
	int index;
	int seen;
	int error;

	/* The threads the engine's locks are made of. */
	error = browser_threads_set(browser_threads_posix());
	check(error == 0, "threads");

	/* A jar over the queue, and the URL the cookies are of. */
	error = net_cookie_jar_open(NULL, &jar);
	check(error == 0, "jar");
	memset(&url, 0, sizeof(url));
	error = net_url_parse(address, strlen(address), NULL, &url);
	check(error == 0, "url");
	wb_buffer_init(&out);

	/* Nothing is kept while nobody watches. */
	set(jar, &url, "early=1");
	check(net_cookie_changed(jar) == 0, "no watch, no change");

	/* Two watches are both woken, and read the change. */
	error = net_cookie_watch_add(jar, wake, &first, &watch);
	check(error == 0 && watch != NULL, "first watch");
	error = net_cookie_watch_add(jar, wake, &second, &other);
	check(error == 0 && other != NULL, "second watch");
	since = net_cookie_changed(jar);
	set(jar, &url, "a=1");
	check(woken(&first) == 1 && woken(&second) == 1, "both woken");
	check(net_cookie_changed(jar) == since + 1U, "number advances");
	changes(jar, &url, &since, &out);
	check(strstr(wb_buffer_string(&out), "+\x1f" "a\x1f" "1\x1f") != NULL && records(&out) == 1, "set read");
	check(since == net_cookie_changed(jar), "since follows");

	/* The same cookie again is no news; a removal is. */
	set(jar, &url, "a=1");
	check(woken(&first) == 1, "same is quiet");
	set(jar, &url, "a=; max-age=0");
	check(woken(&first) == 2, "removal wakes");
	changes(jar, &url, &since, &out);
	check(strstr(wb_buffer_string(&out), "-\x1f" "a\x1f" "1\x1f") != NULL && records(&out) == 1, "removal read");

	/* A cookie a script may not see, or of another path, is not told. */
	error = net_cookie_store(jar, &url, NET_COOKIE_SAME_SITE, "h=1; HttpOnly", 13U);
	check(error == 0, "http only stored");
	set(jar, &url, "p=1; path=/deep");
	changes(jar, &url, &since, &out);
	check(records(&out) == 0, "hidden changes are not told");

	/* A removed watch is not woken again. */
	net_cookie_watch_remove(jar, watch);
	seen = woken(&first);
	index = woken(&second);
	set(jar, &url, "b=1");
	check(woken(&first) == seen && woken(&second) == index + 1, "removed watch is quiet");

	/* The last one takes the kept changes with it. */
	net_cookie_watch_remove(jar, other);
	seen = woken(&second);
	set(jar, &url, "c=1");
	check(woken(&second) == seen, "no watch is woken");
	since = 0;
	changes(jar, &url, &since, &out);
	check(records(&out) == 0, "changes go with the last watch");

	/* A full ring drops the oldest: of 300 new cookies the last 256 are read. */
	error = net_cookie_watch_add(jar, wake, &first, &watch);
	check(error == 0 && watch != NULL, "watch again");
	since = net_cookie_changed(jar);
	for (index = 0; index < 300; index++) {
		snprintf(text, sizeof(text), "r%d=%d", index, index);
		set(jar, &url, text);
	}
	changes(jar, &url, &since, &out);
	check(records(&out) == 256, "ring keeps 256");
	check(strstr(wb_buffer_string(&out), "\x1f" "r43\x1f") == NULL && strstr(wb_buffer_string(&out), "\x1f" "r44\x1f") != NULL,
	    "ring drops the oldest");

	/* Another thread sets cookies while this one reads: each change is read once. */
	writer.jar = jar;
	writer.url = &url;
	since = net_cookie_changed(jar);
	error = pthread_create(&thread, NULL, write_cookies, &writer);
	check(error == 0, "thread");
	seen = 0;
	for (index = 0; index < 100000 && seen < THREADED; index++) {
		changes(jar, &url, &since, &out);
		seen += records(&out);
	}
	pthread_join(thread, NULL);
	changes(jar, &url, &since, &out);
	seen += records(&out);
	check(seen == THREADED, "threaded changes are all read");

	/* Ends. */
	net_cookie_watch_remove(jar, watch);
	net_cookie_jar_close(jar);
	net_url_release(&url);
	wb_buffer_release(&out);
	if (failures != 0) {
		printf("browser-cookie-watch-host-test: FAIL\n");
		return 1;
	}
	printf("browser-cookie-watch-host-test: PASS\n");
	return 0;
}

/* Counts and reports a failed check. */
static void
check(
	int ok,
	const char *what)
{
	if (ok)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* The wake of a watch. */
static void
wake(
	void *context)
{
	struct watcher *watcher;

	watcher = context;
	pthread_mutex_lock(&watcher->lock);
	watcher->woken++;
	pthread_mutex_unlock(&watcher->lock);
}

/* How often a watcher has been woken. */
static int
woken(
	struct watcher *watcher)
{
	int count;

	pthread_mutex_lock(&watcher->lock);
	count = watcher->woken;
	pthread_mutex_unlock(&watcher->lock);
	return count;
}

/* Sets a cookie as document.cookie does. */
static void
set(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	const char *text)
{
	int error;

	error = net_cookie_store_script(jar, url, NET_COOKIE_SAME_SITE, text, strlen(text));
	check(error == 0, "set");
}

/* Reads the changes after *since into out, which is emptied first. */
static void
changes(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	uint64_t *since,
	struct wb_buffer *out)
{
	int error;

	wb_buffer_clear(out);
	error = net_cookie_changes(jar, url, NET_COOKIE_SAME_SITE, since, out);
	check(error == 0, "changes");
}

/* The records of a list, each ended by 0x1e. */
static int
records(
	const struct wb_buffer *out)
{
	size_t index;
	int count;

	count = 0;
	for (index = 0; index < out->length; index++) {
		if (out->data[index] == 0x1e)
			count++;
	}
	return count;
}

/* Sets the threaded cookies one by one (the pauses let the reader in before the ring fills). */
static void *
write_cookies(
	void *argument)
{
	struct writer *writer;
	char text[64];
	int index;

	writer = argument;
	for (index = 0; index < THREADED; index++) {
		snprintf(text, sizeof(text), "t%d=%d", index, index);
		set(writer->jar, writer->url, text);
	}
	return NULL;
}
