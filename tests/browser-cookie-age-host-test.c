/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the age of a cookie without SameSite (net/cookie.c): a POST
 * from another site at the top level carries it for two minutes after it was
 * set.  Setting it again to another value starts them again, as a site does
 * that leads to a sign-in elsewhere and back; to the same value it does not.
 * The wall clock is the test's, and the jar's storage keeps nothing.
 */

#include "net/net.h"
#include "storage/queue.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A second of the test's clock. */
#define SECOND	INT64_C(1000000000)

/* The time the jar is told. */
static int64_t wall = INT64_C(1800000000) * SECOND;

/* How many failures the checks counted. */
static int failures;

int64_t __wrap_wb_os_wall_ns(void);
static void set(struct net_cookie_jar *jar, const struct net_url *url, const char *text);
static void expect(struct net_cookie_jar *jar, const struct net_url *url, const char *want, const char *what);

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

/* The time of the test's clock. */
int64_t
__wrap_wb_os_wall_ns(void)
{
	return wall;
}

int
main(void)
{
	struct net_cookie_jar *jar;
	struct net_url url;
	const char *address = "https://site.example/";
	int error;

	/* The threads the engine's locks are made of, a jar and the site's URL. */
	error = browser_threads_set(browser_threads_posix());
	if (error == 0)
		error = net_cookie_jar_open((struct wb_storage_queue *)&wall, &jar);
	memset(&url, 0, sizeof(url));
	if (error == 0)
		error = net_url_parse(address, strlen(address), NULL, &url);
	if (error != 0) {
		printf("browser-cookie-age-host-test: FAIL (set up, %d)\n", error);
		return 1;
	}

	/* Just set, they go; those with SameSite=Lax never do. */
	set(jar, &url, "changed=1; secure");
	set(jar, &url, "same=1; secure");
	set(jar, &url, "left=1; secure");
	set(jar, &url, "lax=1; secure; samesite=lax");
	expect(jar, &url, "Cookie: changed=1; same=1; left=1\r\n", "just set");

	/* Two minutes on, none does. */
	wall += 121 * SECOND;
	expect(jar, &url, "", "after two minutes");

	/* Set again: the one of another value is a new one. */
	set(jar, &url, "changed=2; secure");
	set(jar, &url, "same=1; secure");
	set(jar, &url, "lax=2; secure; samesite=lax");
	expect(jar, &url, "Cookie: changed=2\r\n", "set again");

	/* For two minutes more. */
	wall += 121 * SECOND;
	expect(jar, &url, "", "two minutes after that");

	/* The end. */
	net_url_release(&url);
	net_cookie_jar_close(jar);
	if (failures != 0) {
		printf("browser-cookie-age-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-cookie-age-host-test: PASS\n");
	return 0;
}

/* Sets a cookie as a response of the site does. */
static void
set(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	const char *text)
{
	int error;

	/* The Set-Cookie. */
	error = net_cookie_store(jar, url, NET_COOKIE_SAME_SITE, text, strlen(text));
	if (error != 0) {
		printf("FAIL set %s (%d)\n", text, error);
		failures++;
	}
}

/* Checks the Cookie header of a POST to the site from another one, at the top level. */
static void
expect(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	const char *want,
	const char *what)
{
	struct wb_buffer out;
	int error;
	int differs;

	/* The header. */
	wb_buffer_init(&out);
	error = net_cookie_header(jar, url, NET_COOKIE_LAX_UNSAFE, &out);
	differs = strcmp(wb_buffer_string(&out), want);
	if (error != 0 || differs != 0) {
		printf("FAIL %s: %s", what, wb_buffer_string(&out));
		failures++;
	}
	wb_buffer_release(&out);
}
