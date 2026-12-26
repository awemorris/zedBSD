/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record and the replay of HTTP exchanges (record.h).
 *
 * A recorded exchange is a number (the process's, from 0), the response's
 * bytes as they came, and a line of index.tsv.  A replay reads the index
 * once, groups the numbers of one request (the same method, the same hash
 * of the body and the same URL) in the order of the file, and answers the
 * n-th ask of a request with the n-th number of its group (the last one
 * again when the group is used up).  A request whose body is not the one
 * recorded (a body that carries a time, for one) is answered from a group
 * of the same method and URL instead, the first one in the file that is
 * not used up; a request that is not in the index even so is answered
 * with a 404.  The groups are found by a linear search over a
 * hash of the key: a recording has some thousands of requests at most.
 */

#include "net/record.h"
#include "base/stats.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest directory name kept, with its NUL. */
#define RECORD_DIRECTORY_MAX	768U

/* The longest path of a file of the recording, with its NUL. */
#define RECORD_PATH_MAX		(RECORD_DIRECTORY_MAX + 32U)

/* The 64-bit FNV-1a's starting value and prime. */
#define RECORD_FNV_BASIS	UINT64_C(0xcbf29ce484222325)
#define RECORD_FNV_PRIME	UINT64_C(0x100000001b3)

/* The room for the hash of a body in the index: 16 digits or "-", and a NUL. */
#define RECORD_HASH_TEXT_MAX	17U

/* The most digits of a number in the index (more is a damaged line). */
#define RECORD_NUMBER_DIGITS	18U

/* The fields of a line of the index after its number: the method, the hash of the body and the URL. */
#define RECORD_KEY_TABS		2U

/* What a request that was not recorded is answered with. */
#define RECORD_MISS_RESPONSE	"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nContent-Type: text/plain\r\n\r\n"

/* What the environment asks for. */
enum record_mode {
	RECORD_OFF,
	RECORD_RECORDING,
	RECORD_REPLAYING
};

/*
 * The recorded exchanges of one request: its key (the method, the hash of
 * its body and its URL, separated by tabs), a hash of the key to compare
 * quickly, the numbers of the exchanges in the order of the index, and how
 * many of them were answered already.  Made when the index is read; only
 * used is changed afterwards, under the lock.
 */
struct record_group {
	uint32_t hash;
	char *key;
	size_t key_length;
	unsigned long *numbers;
	size_t count;
	size_t capacity;
	size_t used;
};

static void record_load_mode(void *argument);
static void record_load_table(void *argument);
static void record_read_index(const unsigned char *text, size_t length);
static int record_add_line(const unsigned char *line, size_t length);
static int record_add_number(const unsigned char *key, size_t key_length, unsigned long number);
static struct record_group *record_find_near(const char *method, const char *url);
static int record_same_request(const struct record_group *group, const char *method, size_t method_length, const char *url, size_t url_length);
static void record_body_text(const char *method, const unsigned char *body, size_t body_length, char *text);
static int record_has_break(const char *text);
static void record_report_write(int error);
static int record_write_file(const char *path, const char *mode, const unsigned char *bytes, size_t length);

/* Run once: what the environment asks for is read. */
static struct wb_once record_mode_once = WB_ONCE_INIT;

/*
 * What the environment asks for, set by record_load_mode (under
 * record_mode_once) and read only afterwards.
 */
static int record_mode;

/*
 * The directory of the recording or of the replay: a copy of what the
 * environment named, so a later change of the environment does not move
 * it.  Written by record_load_mode and read only afterwards.
 */
static char record_directory[RECORD_DIRECTORY_MAX];

/*
 * Keeps the number of an exchange together with the writing of its files
 * (so the lines of the index come whole and in the order of the numbers),
 * and the use of the replay's groups.
 */
static struct wb_static_mutex record_lock = WB_STATIC_MUTEX_INIT;

/*
 * The number of the next exchange recorded.  It only grows, and is taken
 * under record_lock.
 */
static unsigned long record_counter;

/* Whether a failed write was said on the standard error (once only); 0 before, changed atomically. */
static int record_write_said;

/* Run once: the index of the replay is read. */
static struct wb_once record_table_once = WB_ONCE_INIT;

/*
 * The groups of the replay's index, in the order their first lines came,
 * and how many damaged lines the index had.  Made by record_load_table
 * (under record_table_once) and kept for the process.
 */
static struct record_group *record_groups;
static size_t record_group_count;
static size_t record_group_capacity;
static unsigned long record_bad_lines;

/* Why the table could not be made (ENOMEM), 0 for a table that is there, even an empty one; set with the table. */
static int record_table_error;

/*
 * Tells whether the engine records its exchanges.
 *
 * It does when BROWSER_NET_DUMP names a directory and BROWSER_NET_REPLAY
 * does not.
 */
int
net_record_recording(void)
{
	/* The environment, read the first time. */
	wb_once_run(&record_mode_once, record_load_mode, NULL);

	/* The engine records only when it does not replay. */
	if (record_mode == RECORD_RECORDING)
		return 1;

	return 0;
}

/*
 * Tells whether the engine answers its requests from a recording.
 *
 * It does when BROWSER_NET_REPLAY names a directory.
 */
int
net_record_replaying(void)
{
	/* The environment, read the first time. */
	wb_once_run(&record_mode_once, record_load_mode, NULL);

	/* The engine replays whenever it is asked to. */
	if (record_mode == RECORD_REPLAYING)
		return 1;

	return 0;
}

/*
 * Writes an exchange's raw response and its line of the index.
 *
 * The files are written under the lock, so the numbers and the lines are
 * in order.  Returns the exchange's number, or -1 when the engine does not
 * record, the request cannot be listed in the index (a tab or a line break
 * in its method or URL), or a file could not be written (said once on the
 * standard error); the fetch goes on either way.
 */
long
net_record_exchange(
	const char *method,
	const char *url,
	const unsigned char *body,
	size_t body_length,
	const struct wb_buffer *raw)
{
	char path[RECORD_PATH_MAX];
	char hash[RECORD_HASH_TEXT_MAX];
	struct wb_buffer line;
	const char *method_text;
	const unsigned char *raw_bytes;
	unsigned long number;
	size_t raw_length;
	int recording;
	int broken;
	int error;

	/* Only when the engine records. */
	recording = net_record_recording();
	if (!recording)
		return -1;

	/* A method or a URL with a tab or a line break cannot be a line of the index. */
	method_text = method;
	if (method_text == NULL)
		method_text = "GET";
	broken = record_has_break(method_text);
	if (broken)
		return -1;
	broken = record_has_break(url);
	if (broken)
		return -1;

	/* The bytes of the raw response (none for a response of no bytes). */
	raw_bytes = NULL;
	raw_length = 0;
	if (raw != NULL && raw->data != NULL) {
		raw_bytes = raw->data;
		raw_length = raw->length;
	}

	/* The hash of the request's body, or "-" for none. */
	record_body_text(method_text, body, body_length, hash);

	/* The number and its files are taken together. */
	error = wb_static_mutex_lock(&record_lock);
	if (error != 0)
		return -1;

	number = record_counter;
	record_counter++;

	/* The raw response. */
	snprintf(path, sizeof(path), "%s/%04lu.raw", record_directory, number);
	error = record_write_file(path, "wb", raw_bytes, raw_length);
	if (error != 0) {
		wb_static_mutex_unlock(&record_lock);
		record_report_write(error);
		return -1;
	}

	/* The exchange's line of the index. */
	wb_buffer_init(&line);
	error = wb_buffer_printf(&line, "%04lu\t%s\t%s\t%s\n", number, method_text, hash, url);
	if (error != 0) {
		wb_static_mutex_unlock(&record_lock);
		wb_buffer_release(&line);
		return -1;
	}

	/* The line is appended whole, after the lines of the exchanges before it. */
	snprintf(path, sizeof(path), "%s/index.tsv", record_directory);
	error = record_write_file(path, "ab", line.data, line.length);

	wb_static_mutex_unlock(&record_lock);

	wb_buffer_release(&line);
	if (error != 0) {
		record_report_write(error);
		return -1;
	}

	/* Succeeded: the exchange is number. */
	return (long)number;
}

/*
 * Writes the decoded body of a recorded exchange and the line about it.
 *
 * The body goes to NNNN.bin of the exchange's number, and the standard
 * error gets "net: <path> <status> <type> <url>".  An exchange that was not
 * recorded (a number below 0) writes nothing.
 */
void
net_record_body(
	long number,
	const char *url,
	const struct net_response *response)
{
	char path[RECORD_PATH_MAX];
	const unsigned char *bytes;
	const char *type;
	size_t length;
	int error;

	/* An exchange that was not recorded has no body to keep. */
	if (number < 0)
		return;

	/* The decoded body (an empty file for an empty body). */
	bytes = NULL;
	length = 0;
	if (response->body.data != NULL) {
		bytes = response->body.data;
		length = response->body.length;
	}
	snprintf(path, sizeof(path), "%s/%04ld.bin", record_directory, number);
	error = record_write_file(path, "wb", bytes, length);
	if (error != 0)
		record_report_write(error);

	/* The line that lists the body for whoever reads the standard error. */
	type = "";
	if (response->content_type.data != NULL)
		type = wb_buffer_string(&response->content_type);
	fprintf(stderr, "net: %s %d %s %s\n", path, response->status, type, url);
}

/*
 * Answers a request from the recording.
 *
 * The raw response of the request's next recorded exchange is appended to
 * raw (the last one again once they are all used), or of one of the same
 * method and URL when the body is not the recorded one (said on the
 * standard error); a request that was not recorded gets a 404 and is said
 * on the standard error.  Returns 0,
 * ENOENT when the engine does not replay, ENOMEM, or EIO for a recorded
 * file that cannot be read.
 */
int
net_record_replay(
	const char *method,
	const char *url,
	const unsigned char *body,
	size_t body_length,
	struct wb_buffer *raw)
{
	char path[RECORD_PATH_MAX];
	char hash[RECORD_HASH_TEXT_MAX];
	struct record_group *group;
	struct wb_buffer key;
	const char *method_text;
	unsigned long number;
	uint32_t key_hash;
	size_t position;
	size_t index;
	int replaying;
	int found;
	int near;
	int error;

	/* Only when the engine replays. */
	replaying = net_record_replaying();
	if (!replaying)
		return ENOENT;

	/* The index, read the first time. */
	wb_once_run(&record_table_once, record_load_table, NULL);
	if (record_table_error != 0)
		return record_table_error;

	/* The request's key: the same text the index has after a line's number. */
	method_text = method;
	if (method_text == NULL)
		method_text = "GET";
	record_body_text(method_text, body, body_length, hash);
	wb_buffer_init(&key);
	error = wb_buffer_printf(&key, "%s\t%s\t%s", method_text, hash, url);
	if (error != 0) {
		wb_buffer_release(&key);
		return ENOMEM;
	}
	key_hash = wb_hash_bytes(key.data, key.length);

	/* The group of the request, and the exchange it answers with now. */
	error = wb_static_mutex_lock(&record_lock);
	if (error != 0) {
		wb_buffer_release(&key);
		return error;
	}

	found = 0;
	group = NULL;
	number = 0;
	for (index = 0; index < record_group_count; index++) {
		group = &record_groups[index];
		if (group->hash != key_hash)
			continue;
		if (group->key_length != key.length)
			continue;
		if (memcmp(group->key, key.data, key.length) != 0)
			continue;
		found = 1;
		break;
	}

	/* A body that is not the recorded one is answered as the same method and URL were. */
	near = 0;
	if (!found) {
		group = record_find_near(method_text, url);
		if (group != NULL) {
			found = 1;
			near = 1;
		}
	}

	/* The next number of the group, the last one again when they are used up. */
	if (found) {
		position = group->used;
		if (position >= group->count)
			position = group->count - 1U;
		else
			group->used++;
		number = group->numbers[position];
	}

	wb_static_mutex_unlock(&record_lock);

	wb_buffer_release(&key);

	/* A request that was not recorded is answered "not found". */
	if (!found) {
		error = wb_buffer_append_string(raw, RECORD_MISS_RESPONSE);
		if (error != 0)
			return ENOMEM;
		wb_stats_add(WB_STAT_NET_REPLAY_MISSES_COUNT, 1);
		fprintf(stderr, "net: replay miss %s %s\n", method_text, url);

		/* Succeeded: the 404 is the answer. */
		return 0;
	}

	/* The recorded response, as it came. */
	snprintf(path, sizeof(path), "%s/%04lu.raw", record_directory, number);
	error = wb_file_read(path, raw);
	if (error != 0)
		return EIO;
	wb_stats_add(WB_STAT_NET_REPLAY_HITS_COUNT, 1);
	if (near)
		fprintf(stderr, "net: replay by URL %s %s (%04lu)\n", method_text, url, number);

	/* Succeeded: the recorded response is the answer. */
	return 0;
}

/* Reads what the environment asks for (the once's call). */
static void
record_load_mode(
	void *argument)
{
	const char *dump;
	const char *replay;
	const char *directory;
	size_t length;
	int mode;

	UNUSED_PARAMETER(argument);

	/* The two variables, each of which counts only when it is not empty. */
	dump = getenv("BROWSER_NET_DUMP");
	replay = getenv("BROWSER_NET_REPLAY");
	if (dump != NULL && dump[0] == '\0')
		dump = NULL;
	if (replay != NULL && replay[0] == '\0')
		replay = NULL;

	/* Replaying wins over recording; it says so when both were asked for. */
	mode = RECORD_OFF;
	directory = NULL;
	if (replay != NULL) {
		mode = RECORD_REPLAYING;
		directory = replay;
		if (dump != NULL)
			fprintf(stderr, "net: replay: recording is off while replaying\n");
	} else if (dump != NULL) {
		mode = RECORD_RECORDING;
		directory = dump;
	}

	/* A directory too long to keep is the same as none. */
	if (directory != NULL) {
		length = strlen(directory);
		if (length >= sizeof(record_directory)) {
			fprintf(stderr, "net: record: directory name is too long\n");
			mode = RECORD_OFF;
		} else {
			memcpy(record_directory, directory, length + 1U);
		}
	}

	record_mode = mode;
}

/* Reads the index of the replay into the groups (the once's call); an index that cannot be read is an empty one. */
static void
record_load_table(
	void *argument)
{
	char path[RECORD_PATH_MAX];
	struct wb_buffer text;
	int error;

	UNUSED_PARAMETER(argument);

	/* The index file. */
	wb_buffer_init(&text);
	snprintf(path, sizeof(path), "%s/index.tsv", record_directory);
	error = wb_file_read(path, &text);
	if (error != 0) {
		fprintf(stderr, "net: replay: %s: %s\n", path, strerror(error));
		wb_buffer_release(&text);
		return;
	}

	/* The lines, each into the group of its request. */
	record_read_index(text.data, text.length);
	wb_buffer_release(&text);

	/* The damaged lines, said once. */
	if (record_bad_lines != 0)
		fprintf(stderr, "net: replay: %lu bad lines\n", record_bad_lines);
}

/* Takes the lines of the index one by one; a damaged line is counted and skipped, an empty one skipped. */
static void
record_read_index(
	const unsigned char *text,
	size_t length)
{
	const unsigned char *end;
	size_t position;
	size_t line_length;
	int error;

	/* Each line, up to its line break or the end of the file. */
	position = 0;
	while (position < length) {
		end = memchr(text + position, '\n', length - position);
		if (end != NULL)
			line_length = (size_t)(end - (text + position));
		else
			line_length = length - position;

		/* An empty line says nothing. */
		if (line_length != 0) {
			error = record_add_line(text + position, line_length);
			if (error == EINVAL) {
				record_bad_lines++;
			} else if (error != 0) {
				record_table_error = error;
				return;
			}
		}

		position += line_length + 1U;
	}
}

/*
 * Adds one line of the index (number, method, hash of the body and URL,
 * separated by tabs) to the groups.  Returns 0, EINVAL for a damaged line
 * (not four fields, or a number that is not digits), or ENOMEM.
 */
static int
record_add_line(
	const unsigned char *line,
	size_t length)
{
	const unsigned char *tab;
	unsigned long number;
	size_t digits;
	size_t index;
	size_t tabs;
	int error;

	/* The number, which ends at the first tab. */
	tab = memchr(line, '\t', length);
	if (tab == NULL)
		return EINVAL;
	digits = (size_t)(tab - line);
	if (digits == 0 || digits > RECORD_NUMBER_DIGITS)
		return EINVAL;
	number = 0;
	for (index = 0; index < digits; index++) {
		if (line[index] < '0' || line[index] > '9')
			return EINVAL;
		number = number * 10UL + (unsigned long)(line[index] - '0');
	}

	/* The method, the hash and the URL: exactly two more tabs. */
	tabs = 0;
	for (index = digits + 1U; index < length; index++) {
		if (line[index] == '\t')
			tabs++;
	}
	if (tabs != RECORD_KEY_TABS)
		return EINVAL;

	/* The rest of the line is the request's key. */
	error = record_add_number(tab + 1, length - digits - 1U, number);
	if (error != 0)
		return error;

	/* Succeeded: the line is in its group. */
	return 0;
}

/* Puts a number at the end of the group of a key, making the group when the key is new.  Returns 0 or ENOMEM. */
static int
record_add_number(
	const unsigned char *key,
	size_t key_length,
	unsigned long number)
{
	struct record_group *group;
	struct record_group *grown;
	unsigned long *numbers;
	uint32_t hash;
	size_t capacity;
	size_t index;

	/* The group of the key, when an earlier line made it. */
	hash = wb_hash_bytes(key, key_length);
	group = NULL;
	for (index = 0; index < record_group_count; index++) {
		if (record_groups[index].hash != hash)
			continue;
		if (record_groups[index].key_length != key_length)
			continue;
		if (memcmp(record_groups[index].key, key, key_length) != 0)
			continue;
		group = &record_groups[index];
		break;
	}

	/* A new key makes a group, with room in the table for it. */
	if (group == NULL) {
		if (record_group_count == record_group_capacity) {
			capacity = record_group_capacity * 2U;
			if (capacity == 0)
				capacity = 64U;
			grown = realloc(record_groups, capacity * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			record_groups = grown;
			record_group_capacity = capacity;
		}
		group = &record_groups[record_group_count];
		memset(group, 0, sizeof(*group));
		group->key = malloc(key_length + 1U);
		if (group->key == NULL)
			return ENOMEM;
		memcpy(group->key, key, key_length);
		group->key[key_length] = '\0';
		group->key_length = key_length;
		group->hash = hash;
		record_group_count++;
	}

	/* Room for the number. */
	if (group->count == group->capacity) {
		capacity = group->capacity * 2U;
		if (capacity == 0)
			capacity = 4U;
		numbers = realloc(group->numbers, capacity * sizeof(*numbers));
		if (numbers == NULL)
			return ENOMEM;
		group->numbers = numbers;
		group->capacity = capacity;
	}

	/* The number, after those of the exchanges the file lists before it. */
	group->numbers[group->count] = number;
	group->count++;

	/* Succeeded: the number is in the group. */
	return 0;
}

/*
 * Finds a group of the same method and URL whatever the hash of its body,
 * for a request whose body was not recorded: the first one in the order of
 * the index that is not used up, or else the first one.  Returns NULL when
 * the index has no such group.  Called under the lock.
 */
static struct record_group *
record_find_near(
	const char *method,
	const char *url)
{
	struct record_group *first;
	struct record_group *group;
	size_t method_length;
	size_t url_length;
	size_t index;
	int same;

	/* Each group, in the order of the index. */
	method_length = strlen(method);
	url_length = strlen(url);
	first = NULL;
	for (index = 0; index < record_group_count; index++) {
		group = &record_groups[index];
		same = record_same_request(group, method, method_length, url, url_length);
		if (!same)
			continue;
		if (group->used < group->count)
			return group;
		if (first == NULL)
			first = group;
	}

	if (first == NULL) {
		size_t best = 0, stem = strcspn(url, "?");
		int pass;
		for (pass = 0; pass < 2 && first == NULL; pass++) for (index = 0; index < record_group_count; index++) {
			const char *u, *e; size_t n = 0, l;
			group = &record_groups[index];
			if (strncmp((const char *)group->key, method, method_length) != 0) continue;
			u = memchr(group->key, '\t', group->key_length); if (u == NULL) continue;
			e = (const char *)group->key + group->key_length; u = memchr(u + 1, '\t', (size_t)(e - u - 1)); if (u == NULL) continue;
			u++; l = (size_t)(e - u);
			if (pass == 0 && group->used >= group->count) continue;
			while (n < l && n < url_length && u[n] == url[n]) n++;
			if (n >= stem && (n == l || u[stem] == '?') && n > best) { best = n; first = group; }
		}
	}
	return first;
}

/* Tells whether a group's key (method, hash and URL, separated by tabs) has the method and the URL given. */
static int
record_same_request(
	const struct record_group *group,
	const char *method,
	size_t method_length,
	const char *url,
	size_t url_length)
{
	const char *hash;
	const char *tab;
	size_t rest;

	/* The method, and the tab after it. */
	if (group->key_length <= method_length + 1U)
		return 0;
	if (memcmp(group->key, method, method_length) != 0)
		return 0;
	if (group->key[method_length] != '\t')
		return 0;

	/* The hash, which ends at the next tab. */
	hash = group->key + method_length + 1U;
	rest = group->key_length - method_length - 1U;
	tab = memchr(hash, '\t', rest);
	if (tab == NULL)
		return 0;

	/* The URL, the rest of the key. */
	rest = group->key_length - (size_t)(tab + 1 - group->key);
	if (rest != url_length)
		return 0;
	if (memcmp(tab + 1, url, url_length) != 0)
		return 0;

	return 1;
}

/*
 * Writes the text of a request's body hash into text (RECORD_HASH_TEXT_MAX
 * bytes): "-" for a GET or HEAD without a body, else the 64-bit FNV-1a of
 * the body in 16 lower case hexadecimal digits (an empty body's hash for a
 * method that has no body).
 */
static void
record_body_text(
	const char *method,
	const unsigned char *body,
	size_t body_length,
	char *text)
{
	uint64_t hash;
	size_t index;
	int without_body;
	int is_get;
	int is_head;

	/* A body that is not there is the same as an empty one. */
	if (body == NULL)
		body_length = 0;

	/* A GET or a HEAD that carries nothing is listed without a hash. */
	is_get = strcmp(method, "GET") == 0;
	is_head = strcmp(method, "HEAD") == 0;
	without_body = 0;
	if (body_length == 0 && (is_get || is_head))
		without_body = 1;
	if (without_body) {
		snprintf(text, RECORD_HASH_TEXT_MAX, "-");
		return;
	}

	/* The FNV-1a: each byte is mixed in, then multiplied by the prime. */
	hash = RECORD_FNV_BASIS;
	for (index = 0; index < body_length; index++) {
		hash ^= (uint64_t)body[index];
		hash *= RECORD_FNV_PRIME;
	}
	snprintf(text, RECORD_HASH_TEXT_MAX, "%016llx", (unsigned long long)hash);
}

/* Tells whether a text has a tab or a line break, which a line of the index cannot hold. */
static int
record_has_break(
	const char *text)
{
	size_t index;

	/* Each character. */
	for (index = 0; text[index] != '\0'; index++) {
		if (text[index] == '\t' || text[index] == '\n' || text[index] == '\r')
			return 1;
	}

	return 0;
}

/* Says once on the standard error that the recording's directory could not be written, with the reason. */
static void
record_report_write(
	int error)
{
	int said;

	/* Only the first failure speaks. */
	said = portable_atomic_exchange(&record_write_said, 1, PORTABLE_ACQ_REL);
	if (said != 0)
		return;

	fprintf(stderr, "net: record: %s: %s\n", record_directory, strerror(error));
}

/* Writes bytes into a file opened with mode ("wb" replaces, "ab" appends).  Returns 0, or the errno value of what failed. */
static int
record_write_file(
	const char *path,
	const char *mode,
	const unsigned char *bytes,
	size_t length)
{
	FILE *file;
	size_t written;
	int error;

	/* The file. */
	file = fopen(path, mode);
	if (file == NULL)
		return errno;

	/* The bytes, in one write. */
	written = 0;
	if (length != 0)
		written = fwrite(bytes, 1U, length, file);
	error = 0;
	if (written != length)
		error = EIO;

	/* The close is what flushes them, so it is checked too. */
	if (fclose(file) != 0 && error == 0)
		error = errno;

	/* Reports what the file took. */
	return error;
}
