/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What net/cookie.c and page/storage.c do when the storage queue refuses a
 * write or a remove (EAGAIN: it is full; ENOMEM: no memory).  The two files
 * are linked against the queue functions of this file, which keep records
 * in memory, refuse while asked to, and count what they were asked:
 *
 *   - a remove of a cookie whose record could not be read at startup, when
 *     refused, is asked again at the next deletion of that cookie;
 *   - a localStorage area whose write was refused is written once more when
 *     the instance's areas are flushed, and only once;
 *   - an area whose record still cannot be read is not written at all.
 *
 * Last line: browser-storage-refuse-host-test: PASS or FAIL.
 */

#include "page/page.h"
#include "net/net.h"
#include "storage/instance.h"
#include "storage/queue.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most records the fake queue keeps. */
#define FAKE_RECORDS	8U

/*
 * One record of the fake queue: its space, its key and its bytes (NULL
 * with used set for an empty record).
 */
struct fake_record {
	int used;
	unsigned space;
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	unsigned char *bytes;
	size_t length;
};

/*
 * The fake queue: its records, what it refuses with (0 for nothing), what a
 * read fails with (0 for nothing), and how many writes and removes it was
 * asked for.  It is the whole of struct wb_storage_queue here.
 */
struct wb_storage_queue {
	struct fake_record records[FAKE_RECORDS];
	int refuse;
	int read_error;
	size_t writes;
	size_t removes;
};

/* The instance every page of this test belongs to (page_instance). */
static struct browser_instance test_instance;

/* The number of checks that failed. */
static int test_failures;

static void check(int condition, const char *name, int refusal, const char *what);
static struct fake_record *fake_find(struct wb_storage_queue *queue, unsigned space, const char *key);
static void fake_release(struct wb_storage_queue *queue);
static void test_cookie_remove_refused(int refusal);
static void test_area_write_refused(int refusal);
static void test_area_still_unread(int refusal);

/* The page's instance, as page.c reports it: the one of this test. */
struct browser_instance *
page_instance(
	struct page *page)
{
	/* Every page of the test shares the instance. */
	(void)page;
	return &test_instance;
}

/* Lists the keys of a space's records, as the queue's list does. */
int
wb_storage_queue_list(
	struct wb_storage_queue *queue,
	unsigned space,
	struct wb_buffer *keys,
	size_t *count)
{
	size_t index;
	int error;

	/* Each record of the space, its key with its NUL. */
	*count = 0;
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (queue->records[index].used == 0 || queue->records[index].space != space)
			continue;
		error = wb_buffer_append(keys, queue->records[index].key, strlen(queue->records[index].key) + 1U);
		if (error != 0)
			return error;
		(*count)++;
	}

	/* Succeeded: the keys are listed. */
	return 0;
}

/* Reads a record, or fails as the queue was told to. */
int
wb_storage_queue_read(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key,
	struct wb_buffer *out,
	int *found)
{
	struct fake_record *record;
	int error;

	/* A queue told to fail its reads finds nothing. */
	*found = 0;
	if (queue->read_error != 0)
		return queue->read_error;

	/* A record that is absent is found 0. */
	record = fake_find(queue, space, key);
	if (record == NULL)
		return 0;

	/* Its bytes. */
	error = wb_buffer_append(out, record->bytes, record->length);
	if (error != 0)
		return error;

	/* Succeeded: the record was read. */
	*found = 1;
	return 0;
}

/* Keeps a record's new bytes, unless the queue refuses. */
int
wb_storage_queue_write(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key,
	const void *bytes,
	size_t length)
{
	struct fake_record *record;
	unsigned char *copy;
	size_t index;

	/* Counted, then refused while asked to. */
	queue->writes++;
	if (queue->refuse != 0)
		return queue->refuse;

	/* The record of the key, or a free one. */
	record = fake_find(queue, space, key);
	for (index = 0; record == NULL && index < FAKE_RECORDS; index++) {
		if (queue->records[index].used == 0)
			record = &queue->records[index];
	}
	if (record == NULL)
		return ENOSPC;

	/* Its new bytes. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return ENOMEM;
	if (length > 0)
		memcpy(copy, bytes, length);
	free(record->bytes);
	record->bytes = copy;
	record->length = length;
	record->space = space;
	record->used = 1;
	snprintf(record->key, sizeof(record->key), "%s", key);

	/* Succeeded: the record is kept. */
	return 0;
}

/* Removes a record, unless the queue refuses. */
int
wb_storage_queue_remove(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key)
{
	struct fake_record *record;

	/* Counted, then refused while asked to. */
	queue->removes++;
	if (queue->refuse != 0)
		return queue->refuse;

	/* The record goes. */
	record = fake_find(queue, space, key);
	if (record != NULL) {
		free(record->bytes);
		memset(record, 0, sizeof(*record));
	}

	/* Succeeded: the key has no record. */
	return 0;
}

/* The errors recorded for the console are not looked at here. */
void
wb_storage_queue_record_error(
	struct wb_storage_queue *queue,
	int error)
{
	/* Nothing is kept. */
	(void)queue;
	(void)error;
}

/* Runs the cases with each way the queue refuses. */
int
main(
	void)
{
	static const int refusals[] = { EAGAIN, ENOMEM };
	size_t index;
	int error;

	/* The POSIX thread table, which the locks need. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("browser-storage-refuse-host-test: FAIL (threads)\n");
		return 1;
	}

	/* The instance's lock and its empty table of areas. */
	error = wb_mutex_init(&test_instance.storage_lock);
	if (error != 0) {
		printf("browser-storage-refuse-host-test: FAIL (mutex)\n");
		return 1;
	}

	/* Each refusal against each case. */
	for (index = 0; index < sizeof(refusals) / sizeof(refusals[0]); index++) {
		test_cookie_remove_refused(refusals[index]);
		test_area_write_refused(refusals[index]);
		test_area_still_unread(refusals[index]);
	}
	wb_mutex_destroy(&test_instance.storage_lock);

	/* The verdict. */
	if (test_failures != 0) {
		printf("browser-storage-refuse-host-test: FAIL (%d failures)\n", test_failures);
		return 1;
	}
	printf("browser-storage-refuse-host-test: PASS\n");
	return 0;
}

/* Prints one check's verdict and counts a failure. */
static void
check(
	int condition,
	const char *name,
	int refusal,
	const char *what)
{
	const char *verdict;

	/* The verdict word. */
	verdict = "PASS";
	if (condition == 0) {
		verdict = "FAIL";
		test_failures++;
	}
	printf("%s %s (%s): %s\n", verdict, name, refusal == EAGAIN ? "EAGAIN" : "ENOMEM", what);
}

/* Finds the record of a space and key, or NULL. */
static struct fake_record *
fake_find(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key)
{
	size_t index;
	int differs;

	/* The first used record with both. */
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (queue->records[index].used == 0 || queue->records[index].space != space)
			continue;
		differs = strcmp(queue->records[index].key, key);
		if (differs == 0)
			return &queue->records[index];
	}

	/* No such record. */
	return NULL;
}

/* Frees the records' bytes. */
static void
fake_release(
	struct wb_storage_queue *queue)
{
	size_t index;

	/* Each record. */
	for (index = 0; index < FAKE_RECORDS; index++)
		free(queue->records[index].bytes);
}

/*
 * A cookie's record cannot be read at startup; the script deletes the
 * cookie while the queue refuses, then deletes it again once it accepts.
 */
static void
test_cookie_remove_refused(
	int refusal)
{
	static const char set_text[] = "keep=orig; max-age=3600";
	static const char delete_text[] = "keep=; max-age=0";
	struct wb_storage_queue queue;
	struct net_cookie_jar *jar;
	struct net_url url;
	size_t removes;
	size_t index;
	int records;
	int error;

	/* A first run keeps the cookie's record. */
	memset(&queue, 0, sizeof(queue));
	error = net_url_parse("http://a.test/", strlen("http://a.test/"), NULL, &url);
	check(error == 0, "cookie_remove_refused", refusal, "url parsed");
	if (error != 0)
		return;
	error = net_cookie_jar_open(&queue, &jar);
	check(error == 0, "cookie_remove_refused", refusal, "jar opened");
	if (error != 0) {
		net_url_release(&url);
		return;
	}
	error = net_cookie_store_script(jar, &url, NET_COOKIE_SAME_SITE, set_text, strlen(set_text));
	check(error == 0 && queue.writes == 1U, "cookie_remove_refused", refusal, "record written");
	net_cookie_jar_close(jar);

	/* The next run cannot read it. */
	queue.read_error = EIO;
	error = net_cookie_jar_open(&queue, &jar);
	check(error == 0 && queue.removes == 0U, "cookie_remove_refused", refusal, "unread record kept at startup");
	queue.read_error = 0;
	if (error != 0) {
		fake_release(&queue);
		net_url_release(&url);
		return;
	}

	/* The deletion is refused: the record is still there. */
	queue.refuse = refusal;
	(void)net_cookie_store_script(jar, &url, NET_COOKIE_SAME_SITE, delete_text, strlen(delete_text));
	removes = queue.removes;
	check(removes == 1U, "cookie_remove_refused", refusal, "remove asked while refused");

	/* The queue accepts again, and the same deletion asks again. */
	queue.refuse = 0;
	(void)net_cookie_store_script(jar, &url, NET_COOKIE_SAME_SITE, delete_text, strlen(delete_text));
	check(queue.removes == removes + 1U, "cookie_remove_refused", refusal, "remove asked again");
	records = 0;
	for (index = 0; index < FAKE_RECORDS; index++) {
		if (queue.records[index].used != 0)
			records++;
	}
	check(records == 0, "cookie_remove_refused", refusal, "record gone");

	/* Once removed, a further deletion asks nothing. */
	removes = queue.removes;
	(void)net_cookie_store_script(jar, &url, NET_COOKIE_SAME_SITE, delete_text, strlen(delete_text));
	check(queue.removes == removes, "cookie_remove_refused", refusal, "forgotten after the accepted remove");

	/* The jar and the records go. */
	net_cookie_jar_close(jar);
	net_url_release(&url);
	fake_release(&queue);
}

/*
 * A localStorage write is refused; the flush writes the area once more,
 * whether the queue accepts by then or still refuses.
 */
static void
test_area_write_refused(
	int refusal)
{
	static const uint16_t item_key[] = { 'k' };
	static const uint16_t item_value[] = { 'v' };
	const struct bind_storage_calls *calls;
	struct wb_storage_queue queue;
	struct page *page;
	size_t writes;
	int still;
	int error;

	/* Once with a queue that accepts at the flush, once with one that does not. */
	calls = page_storage_calls();
	for (still = 0; still < 2; still++) {
		memset(&queue, 0, sizeof(queue));
		page = calloc(1, sizeof(*page));
		check(page != NULL, "area_write_refused", refusal, "page made");
		if (page == NULL)
			return;
		page->origin.kind = BIND_ORIGIN_TUPLE;
		snprintf(page->origin.text, sizeof(page->origin.text), "%s", "http://a.test");
		test_instance.queue = &queue;
		wb_vector_init(&test_instance.storage_areas, sizeof(void *));

		/* The write is refused. */
		queue.refuse = refusal;
		error = calls->set(page, NULL, BIND_STORAGE_LOCAL, item_key, 1U, item_value, 1U);
		check(error == 0 && queue.writes == 1U, "area_write_refused", refusal, "write refused");

		/* The flush tries exactly once more. */
		if (still == 0)
			queue.refuse = 0;
		writes = queue.writes;
		page_storage_flush(&test_instance);
		check(queue.writes == writes + 1U, "area_write_refused", refusal, "flush tries once");
		if (still == 0) {
			check(queue.records[0].used != 0, "area_write_refused", refusal, "record kept after the flush");

			/* A written area is not written again. */
			writes = queue.writes;
			page_storage_flush(&test_instance);
			check(queue.writes == writes, "area_write_refused", refusal, "nothing left to write");
		} else {
			check(queue.records[0].used == 0, "area_write_refused", refusal, "nothing kept while refused");
		}

		/* The areas, the page and the records go. */
		page_storage_release(&test_instance.storage_areas);
		wb_vector_release(&test_instance.storage_areas);
		free(page);
		fake_release(&queue);
	}
}

/*
 * An area whose record cannot be read is neither written by a set nor by
 * the flush.
 */
static void
test_area_still_unread(
	int refusal)
{
	static const uint16_t item_key[] = { 'k' };
	static const uint16_t item_value[] = { 'v' };
	const struct bind_storage_calls *calls;
	struct wb_storage_queue queue;
	struct page *page;
	int error;

	/* A page over a queue whose reads fail. */
	calls = page_storage_calls();
	memset(&queue, 0, sizeof(queue));
	queue.read_error = EIO;
	page = calloc(1, sizeof(*page));
	check(page != NULL, "area_still_unread", refusal, "page made");
	if (page == NULL)
		return;
	page->origin.kind = BIND_ORIGIN_TUPLE;
	snprintf(page->origin.text, sizeof(page->origin.text), "%s", "http://a.test");
	test_instance.queue = &queue;
	wb_vector_init(&test_instance.storage_areas, sizeof(void *));

	/* Neither the set nor the flush writes over the unread record. */
	error = calls->set(page, NULL, BIND_STORAGE_LOCAL, item_key, 1U, item_value, 1U);
	check(error == 0, "area_still_unread", refusal, "item set in memory");
	page_storage_flush(&test_instance);
	check(queue.writes == 0U && queue.removes == 0U, "area_still_unread", refusal, "nothing written");

	/* The area, the page and the records go. */
	page_storage_release(&test_instance.storage_areas);
	wb_vector_release(&test_instance.storage_areas);
	free(page);
	fake_release(&queue);
}
