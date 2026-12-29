/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the last look the browser takes at a request before it is
 * sent (net/http.c), and at the cookies its storage kept (net/cookie.c).
 *
 * The rows are what no page can give any more, since the binding refuses it
 * first: here net_http_request_text_send is called with it as it is.  The jar
 * is opened over a storage whose records were changed after they were
 * written, as a program that let such a cookie in would have left them.
 */

#include "net/net.h"
#include "storage/queue.h"
#include "storage/records.h"
#include "userland/desktop/browser/shell/shell.h"

#include <browser/browser.h>
#include <browser/storage.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The records the storage holds at most. */
#define RECORDS		4

/* One request: its method (NULL: none given), its header lines, its body (NULL: none), and whether it may be sent. */
struct row {
	const char *method;
	const char *headers;
	const char *body;
	int sent;
};

/* One record of the storage: its key and bytes, as long as bytes is not NULL. */
struct record {
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	unsigned char *bytes;
	size_t length;
};

/* The requests looked at. */
static const struct row rows[] = {
	{ NULL, NULL, NULL, 1 },
	{ "GET", "X: 1\r\n", NULL, 1 },
	{ "PATCH", "X: a: b c\r\nY:\r\n", "z", 1 },
	{ "POST", "X: 1\n", "", 1 },
	{ "DELETE", "X: 1", "z", 1 },
	{ "gets", NULL, "z", 1 },
	{ "HEAD", "Host: h\r\nX: \t1\r\n", NULL, 1 },
	{ "", NULL, NULL, 0 },
	{ "G T", NULL, NULL, 0 },
	{ "G\tT", NULL, NULL, 0 },
	{ "GET\n", NULL, NULL, 0 },
	{ "GET\r\nX: 1", NULL, NULL, 0 },
	{ "G\177T", NULL, NULL, 0 },
	{ NULL, NULL, "z", 0 },
	{ "GET", NULL, "z", 0 },
	{ "GET", NULL, "", 0 },
	{ "get", NULL, "z", 0 },
	{ "HEAD", NULL, "z", 0 },
	{ "Head", NULL, "z", 0 },
	{ "GET", "X\r\n", NULL, 0 },
	{ "GET", ": 1\r\n", NULL, 0 },
	{ "GET", "X : 1\r\n", NULL, 0 },
	{ "GET", " X: 1\r\n", NULL, 0 },
	{ "GET", "X: 1\r\n\r\nY: 2\r\n", NULL, 0 },
	{ "GET", "X: 1\rY: 2\r\n", NULL, 0 },
	{ "GET", "X: 1\r\r\n", NULL, 0 }
};

/* The storage's records, which outlive the jars opened over them. */
static struct record records[RECORDS];

static int store_read(void *context, unsigned space, const char *key, struct browser_storage_sink *sink, int *found);
static int store_write(void *context, unsigned space, const char *key, const void *bytes, size_t length);
static int store_remove(void *context, unsigned space, const char *key);
static int store_list(void *context, unsigned space, int (*each)(void *each_context, const char *key), void *each_context);
static int store_clear(void *context, unsigned space);
static struct record *store_find(const char *key);
static int check_row(const struct row *row);
static int check_jar(void);

/*
 * Checks each request, then the jar.
 */
int
main(void)
{
	size_t index;
	int failed;

	/* The requests. */
	failed = 0;
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		if (!check_row(&rows[index])) {
			printf("FAIL request %lu\n", (unsigned long)index);
			failed++;
		}
	}

	/* The cookies the storage kept. */
	if (!check_jar()) {
		printf("FAIL stored cookies\n");
		failed++;
	}
	printf("%s\n", failed == 0 ? "PASS" : "FAIL");
	return failed == 0 ? 0 : 1;
}

/* Tells whether a request is written, or refused, as its row says. */
static int
check_row(
	const struct row *row)
{
	struct net_url url;
	struct net_send send;
	struct wb_buffer text;
	const char *place;
	int error;
	int good;

	/* The request, to a place of no other interest. */
	place = "http://127.0.0.1/p?q";
	if (net_url_parse(place, strlen(place), NULL, &url) != 0)
		return 0;
	memset(&send, 0, sizeof(send));
	send.method = row->method;
	send.headers = row->headers;
	send.body = (const unsigned char *)row->body;
	if (row->body != NULL)
		send.body_length = strlen(row->body);

	/* Its text, after bytes that were there before it. */
	wb_buffer_init(&text);
	error = wb_buffer_append_string(&text, "before\r\n");
	if (error == 0)
		error = net_http_request_text_send(NULL, &url, &text, 1, NULL, NET_FETCH_SCRIPT_API, &send);
	good = (error == 0) == (row->sent != 0);
	wb_buffer_release(&text);
	net_url_release(&url);
	return good;
}

/* Tells whether a jar opened over a kept cookie with a line's end in it drops it, record and all, and keeps another. */
static int
check_jar(void)
{
	static const struct browser_storage_calls calls = {
		BROWSER_STORAGE_VERSION, store_read, store_write, store_remove, store_list, store_clear, NULL, NULL
	};
	static const char *const cookies[] = { "good=1; max-age=1000", "poor=1ZZX-Added: 1; max-age=1000" };
	struct wb_storage_queue *queue;
	struct net_cookie_jar *jar;
	struct net_url url;
	struct wb_buffer header;
	const char *place;
	size_t index;
	size_t at;
	int changed;
	int left;
	int good;

	/* The storage's thread is made with the program's threads. */
	place = "http://127.0.0.1/";
	if (browser_threads_set(shell_threads()) != 0 || net_url_parse(place, strlen(place), NULL, &url) != 0)
		return 0;

	/* Two cookies are kept. */
	if (wb_storage_queue_open(&calls, NULL, &queue) != 0 || net_cookie_jar_open(queue, &jar) != 0)
		return 0;
	for (index = 0; index < 2U; index++)
		(void)net_cookie_store_script(jar, &url, NET_COOKIE_SAME_SITE, cookies[index], strlen(cookies[index]));
	net_cookie_jar_close(jar);
	wb_storage_queue_close(queue);

	/* A line's end takes the place of the two marks in the record of one. */
	changed = 0;
	for (index = 0; index < RECORDS; index++) {
		for (at = 0; records[index].bytes != NULL && at + 1U < records[index].length; at++) {
			if (records[index].bytes[at] != 'Z' || records[index].bytes[at + 1U] != 'Z')
				continue;
			records[index].bytes[at] = '\r';
			records[index].bytes[at + 1U] = '\n';
			changed++;
		}
	}

	/* A jar opened again sends the other alone. */
	if (wb_storage_queue_open(&calls, NULL, &queue) != 0 || net_cookie_jar_open(queue, &jar) != 0)
		return 0;
	wb_buffer_init(&header);
	good = net_cookie_header(jar, &url, NET_COOKIE_SAME_SITE, &header) == 0 && changed == 1;
	good = good && strcmp(wb_buffer_string(&header), "Cookie: good=1\r\n") == 0;
	wb_buffer_release(&header);
	net_cookie_jar_close(jar);
	wb_storage_queue_close(queue);
	net_url_release(&url);

	/* And its record is the only one left. */
	left = 0;
	for (index = 0; index < RECORDS; index++) {
		if (records[index].bytes != NULL)
			left++;
		free(records[index].bytes);
		records[index].bytes = NULL;
	}
	return good && left == 1;
}

/* Finds the record of a key, or a free one when key is NULL; NULL when there is none. */
static struct record *
store_find(
	const char *key)
{
	size_t index;

	for (index = 0; index < RECORDS; index++) {
		if (key == NULL && records[index].bytes == NULL)
			return &records[index];
		if (key != NULL && records[index].bytes != NULL && strcmp(records[index].key, key) == 0)
			return &records[index];
	}
	return NULL;
}

/* Reads a record (struct browser_storage_calls). */
static int
store_read(
	void *context,
	unsigned space,
	const char *key,
	struct browser_storage_sink *sink,
	int *found)
{
	struct record *record;

	(void)context;
	(void)space;
	record = store_find(key);
	*found = record != NULL;
	if (record == NULL)
		return 0;
	return browser_storage_sink_append(sink, record->bytes, record->length);
}

/* Writes a record in place of the one of its key. */
static int
store_write(
	void *context,
	unsigned space,
	const char *key,
	const void *bytes,
	size_t length)
{
	struct record *record;

	(void)store_remove(context, space, key);
	record = store_find(NULL);
	if (record == NULL)
		return 1;
	record->bytes = malloc(length + 1U);
	if (record->bytes == NULL)
		return 1;
	strcpy(record->key, key);
	memcpy(record->bytes, bytes, length);
	record->length = length;
	return 0;
}

/* Removes a record, if it is there. */
static int
store_remove(
	void *context,
	unsigned space,
	const char *key)
{
	struct record *record;

	(void)context;
	(void)space;
	record = store_find(key);
	if (record != NULL) {
		free(record->bytes);
		record->bytes = NULL;
	}
	return 0;
}

/* Gives each key: all the records are cookies. */
static int
store_list(
	void *context,
	unsigned space,
	int (*each)(void *each_context, const char *key),
	void *each_context)
{
	size_t index;
	int stopped;

	(void)context;
	stopped = 0;
	for (index = 0; index < RECORDS && stopped == 0; index++) {
		if (space == BROWSER_STORAGE_COOKIES && records[index].bytes != NULL)
			stopped = each(each_context, records[index].key);
	}
	return stopped;
}

/* Removes every record; the jar never asks for it. */
static int
store_clear(
	void *context,
	unsigned space)
{
	(void)context;
	(void)space;
	return 0;
}
