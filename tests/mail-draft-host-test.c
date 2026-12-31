/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the drafts of an account (mailsync/draft.c), of the record of
 * a change (ol_queue_record), and of a draft as a message
 * (ml_compose_draft, ml_compose_without).  Every expected value is worked out
 * from the rules of draft.h.
 */

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/mailer/mail.h"
#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/mailsync/waiting.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

/* The uuids the test writes by hand. */
#define UUID_A	"11111111-1111-4111-8111-111111111111"
#define UUID_B	"22222222-2222-4222-8222-222222222222"
#define UUID_C	"33333333-3333-4333-8333-333333333333"
#define UUID_D	"44444444-4444-4444-8444-444444444444"

static int failures;
static const char *out_directory;
static char account[PATH_MAX];

/* A step the test stops the process at, or fails, at its nth use. */
static const char *kill_point;
static const char *fail_point;
static int fail_error;
static unsigned point_nth;
static unsigned point_seen;

int mb_draft_test_point(const char *point);

static void test_check(int ok, int line, const char *text);
static void test_account(const char *name);
static void test_path(char *path, size_t room, const char *name);
static void test_write(const char *name, const char *text);
static int test_exists(const char *name);
static void test_old(const char *name);
static size_t test_files(void);
static void test_text(char **field, const char *text);
static int test_is(const struct mb_draft *draft, const char *body, unsigned number, const char *bytes);
static void test_draft_one(struct mb_draft *draft, const char *body, const char *bytes, unsigned *number);
static void test_round_trip(void);
static void test_send_note(void);
static void test_numbers(void);
static void test_stopped(void);
static int test_change(struct mb_draft *draft);
static void test_limits(void);
static void test_listing(void);
static void test_state(void);
static void test_marks(void);
static void test_message(void);

/* Runs every part and tells how many checks failed. */
int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		printf("mail-draft: FAIL (usage)\n");
		return 2;
	}
	out_directory = argv[1];

	test_round_trip();
	test_send_note();
	test_numbers();
	test_stopped();
	test_limits();
	test_listing();
	test_state();
	test_marks();
	test_message();

	/* Reports the failures. */
	if (failures != 0) {
		printf("mail-draft: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mail-draft: PASS\n");
	return 0;
}

/* The steps the test stops at, or makes fail. */
int
mb_draft_test_point(
	const char *point)
{
	int differs;

	if (kill_point != NULL) {
		differs = strcmp(point, kill_point);
		if (differs == 0 && point_seen++ == point_nth)
			_exit(7);
	}
	if (fail_point != NULL) {
		differs = strcmp(point, fail_point);
		if (differs == 0 && point_seen++ == point_nth)
			return fail_error;
	}
	return 0;
}

/* Counts a check that did not hold. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	if (ok)
		return;
	failures++;
	printf("FAIL line %d: %s\n", line, text);
}

/* Makes a new account directory. */
static void
test_account(
	const char *name)
{
	int made;

	(void)snprintf(account, sizeof(account), "%s/%s-%ld", out_directory, name, (long)getpid());
	made = mkdir(account, 0700);
	CHECK(made == 0);
}

/* The path of a file of drafts/. */
static void
test_path(
	char *path,
	size_t room,
	const char *name)
{
	(void)snprintf(path, room, "%s/drafts/%s", account, name);
}

/* Writes a file of drafts/ by hand. */
static void
test_write(
	const char *name,
	const char *text)
{
	char path[PATH_MAX];
	FILE *file;
	char directory[PATH_MAX + 8];

	(void)snprintf(directory, sizeof(directory), "%s/drafts", account);
	(void)mkdir(directory, 0700);
	test_path(path, sizeof(path), name);
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	(void)fputs(text, file);
	(void)fclose(file);
}

/* Whether a file of drafts/ is there. */
static int
test_exists(
	const char *name)
{
	struct stat status;
	char path[PATH_MAX];
	int failed;

	test_path(path, sizeof(path), name);
	failed = lstat(path, &status);
	return failed == 0;
}

/* Makes a file of drafts/ two days old. */
static void
test_old(
	const char *name)
{
	struct timespec times[2];
	char path[PATH_MAX];
	int failed;

	test_path(path, sizeof(path), name);
	memset(times, 0, sizeof(times));
	times[0].tv_sec = time(NULL) - 2 * 86400;
	times[1].tv_sec = times[0].tv_sec;
	failed = utimensat(AT_FDCWD, path, times, 0);
	CHECK(failed == 0);
}

/* How many files drafts/ holds. */
static size_t
test_files(
	void)
{
	const struct dirent *entry;
	char directory[PATH_MAX + 8];
	DIR *stream;
	size_t count;

	(void)snprintf(directory, sizeof(directory), "%s/drafts", account);
	stream = opendir(directory);
	if (stream == NULL)
		return 0U;
	count = 0U;
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
			count++;
	}
	(void)closedir(stream);
	return count;
}

/* Sets a text of a draft. */
static void
test_text(
	char **field,
	const char *text)
{
	free(*field);
	*field = strdup(text);
}

/* Whether a draft read has this body and the one file of that number and bytes. */
static int
test_is(
	const struct mb_draft *draft,
	const char *body,
	unsigned number,
	const char *bytes)
{
	unsigned char *read_back;
	size_t length;
	int error;
	int same;

	if (draft->body == NULL || strcmp(draft->body, body) != 0)
		return 0;
	if (draft->file_count != 1U || draft->files[0].number != number)
		return 0;
	error = mb_draft_file_bytes(account, draft, 0U, &read_back, &length);
	if (error != 0)
		return 0;
	same = length == strlen(bytes) && memcmp(read_back, bytes, length) == 0;
	free(read_back);
	return same;
}

/* Stores a draft with a body and one attachment. */
static void
test_draft_one(
	struct mb_draft *draft,
	const char *body,
	const char *bytes,
	unsigned *number)
{
	int error;

	mb_draft_init(draft);
	test_text(&draft->body, body);
	error = mb_draft_new_file(draft, "a.txt", "text/plain", strlen(bytes), number);
	CHECK(error == 0);
	error = mb_draft_put_file(account, draft->uuid, *number, bytes, strlen(bytes));
	CHECK(error == 0);
	error = mb_draft_store(account, draft);
	CHECK(error == 0);
}

/* Every field and three attachments come back; damaged and newer files are told apart. */
static void
test_round_trip(
	void)
{
	struct mb_draft draft;
	struct mb_draft got;
	unsigned char *big;
	unsigned char *bytes;
	unsigned numbers[3];
	size_t length;
	size_t big_length;
	size_t at;
	int error;

	test_account("d1");
	big_length = 5U * 1024U * 1024U;
	big = malloc(big_length);
	for (at = 0; at < big_length; at++)
		big[at] = (unsigned char)(at * 7U + 3U);

	mb_draft_init(&draft);
	test_text(&draft.to, "\xe5\xb1\xb1\xe7\x94\xb0 <a@example.com>, b");
	test_text(&draft.cc, "c@example.com");
	test_text(&draft.subject, "\xe4\xbb\xb6\xe5\x90\x8d");
	test_text(&draft.body, "line one\nline two \"quoted\"\n");
	test_text(&draft.reply_id, "<id@example.com>");
	test_text(&draft.reply_key, "i/0123456789abcdef/M1");
	draft.unsure = 1;
	(void)snprintf(draft.from_change, sizeof(draft.from_change), "%s", UUID_A);
	error = mb_draft_new_file(&draft, "\xe6\x97\xa5\xe6\x9c\xac.txt", "text/plain", 3U, &numbers[0]);
	CHECK(error == 0 && numbers[0] == 1U);
	error = mb_draft_new_file(&draft, "empty", "", 0U, &numbers[1]);
	CHECK(error == 0 && numbers[1] == 2U);
	error = mb_draft_new_file(&draft, "big.bin", "application/octet-stream", big_length, &numbers[2]);
	CHECK(error == 0 && numbers[2] == 3U);
	CHECK(strlen(draft.uuid) == 36U);
	error = mb_draft_put_file(account, draft.uuid, 1U, "abc", 3U);
	CHECK(error == 0);
	error = mb_draft_put_file(account, draft.uuid, 2U, NULL, 0U);
	CHECK(error == 0);
	error = mb_draft_put_file(account, draft.uuid, 3U, big, big_length);
	CHECK(error == 0);
	error = mb_draft_store(account, &draft);
	CHECK(error == 0);

	error = mb_draft_read(account, draft.uuid, &got);
	CHECK(error == 0);
	CHECK(strcmp(got.to, draft.to) == 0 && strcmp(got.cc, draft.cc) == 0);
	CHECK(strcmp(got.subject, draft.subject) == 0 && strcmp(got.body, draft.body) == 0);
	CHECK(strcmp(got.reply_id, draft.reply_id) == 0 && strcmp(got.reply_key, draft.reply_key) == 0);
	CHECK(got.unsure == 1 && strcmp(got.from_change, UUID_A) == 0 && got.saved == draft.saved);
	CHECK(got.file_count == 3U && got.next_number == 4U);
	CHECK(strcmp(got.files[0].name, "\xe6\x97\xa5\xe6\x9c\xac.txt") == 0 && got.files[0].size == 3);
	CHECK(strcmp(got.files[1].type, "") == 0 && got.files[1].size == 0);
	error = mb_draft_file_bytes(account, &got, 2U, &bytes, &length);
	CHECK(error == 0 && length == big_length && memcmp(bytes, big, length) == 0);
	free(bytes);
	mb_draft_clear(&got);

	/* An empty draft, a newer version's, a cut one, and one whose file is missing. */
	mb_draft_clear(&draft);
	error = mb_draft_store(account, &draft);
	CHECK(error == 0);
	error = mb_draft_read(account, draft.uuid, &got);
	CHECK(error == 0 && got.to == NULL && got.body == NULL && got.file_count == 0U);
	mb_draft_clear(&got);
	test_write(UUID_B ".json", "{\"v\":2,\"saved\":1}");
	error = mb_draft_read(account, UUID_B, &got);
	CHECK(error == ENOTSUP);
	test_write(UUID_C ".json", "{\"v\":1,\"saved\":");
	error = mb_draft_read(account, UUID_C, &got);
	CHECK(error == EIO);
	test_write(UUID_D ".json", "{\"v\":1,\"saved\":1,\"files\":[{\"n\":1,\"name\":\"x\",\"size\":2}]}");
	error = mb_draft_read(account, UUID_D, &got);
	CHECK(error == EIO);
	test_write(UUID_D ".1", "abc");
	error = mb_draft_read(account, UUID_D, &got);
	CHECK(error == EIO);
	error = mb_draft_read(account, "55555555-5555-4555-8555-555555555555", &got);
	CHECK(error == ENOENT);
	mb_draft_clear(&draft);
	free(big);
}

/* The send that may be there already is written with the draft and read back; a broken one is no mark, and the draft opens. */
static void
test_send_note(
	void)
{
	static const char *const broken[] = {
		"{\"v\":1,\"body\":\"words\",\"saved\":1,\"send_uuid\":\"" UUID_A "\",\"send_mark\":\"fedcba987654321\",\"send_draft\":\"" UUID_B "\"}",
		"{\"v\":1,\"body\":\"words\",\"saved\":1,\"send_uuid\":\"" UUID_A "\",\"send_mark\":\"fedcba987654321g\",\"send_draft\":\"" UUID_B "\"}",
		"{\"v\":1,\"body\":\"words\",\"saved\":1,\"send_uuid\":\"" UUID_A "\",\"send_mark\":\"fedcba98765432100\",\"send_draft\":\"" UUID_B "\"}",
		"{\"v\":1,\"body\":\"words\",\"saved\":1,\"send_uuid\":\"1111\",\"send_mark\":\"fedcba9876543210\",\"send_draft\":\"" UUID_B "\"}",
		"{\"v\":1,\"body\":\"words\",\"saved\":1,\"send_uuid\":1,\"send_mark\":\"fedcba9876543210\",\"send_draft\":\"" UUID_B "\"}",
		"{\"v\":1,\"body\":\"words\",\"saved\":1,\"send_uuid\":\"" UUID_A "\",\"send_mark\":\"fedcba9876543210\"}",
		"{\"v\":1,\"body\":\"words\",\"saved\":1,\"send_mark\":\"fedcba9876543210\",\"send_draft\":\"" UUID_B "\"}",
	};
	struct mb_draft draft;
	struct mb_draft got;
	size_t at;
	int error;

	test_account("s1");

	/* The three fields come back as written. */
	mb_draft_init(&draft);
	test_text(&draft.body, "words");
	(void)snprintf(draft.send_uuid, sizeof(draft.send_uuid), "%s", UUID_A);
	draft.send_mark = UINT64_C(0xfedcba9876543210);
	(void)snprintf(draft.send_draft, sizeof(draft.send_draft), "%s", UUID_B);
	error = mb_draft_store(account, &draft);
	CHECK(error == 0);
	error = mb_draft_read(account, draft.uuid, &got);
	CHECK(error == 0);
	CHECK(strcmp(got.send_uuid, UUID_A) == 0 && strcmp(got.send_draft, UUID_B) == 0);
	CHECK(got.send_mark == UINT64_C(0xfedcba9876543210));
	mb_draft_clear(&got);
	mb_draft_clear(&draft);

	/* A draft written without them has none. */
	test_write(UUID_C ".json", "{\"v\":1,\"body\":\"words\",\"saved\":1,\"cc\":\"c@example.com\"}");
	error = mb_draft_read(account, UUID_C, &got);
	CHECK(error == 0);
	CHECK(got.send_uuid[0] == '\0' && got.send_mark == 0U && got.send_draft[0] == '\0');
	mb_draft_clear(&got);

	/* A broken one, or a part of one, is none: the draft is read all the same. */
	for (at = 0U; at < sizeof(broken) / sizeof(broken[0]); at++) {
		test_write(UUID_D ".json", broken[at]);
		error = mb_draft_read(account, UUID_D, &got);
		CHECK(error == 0);
		if (error != 0)
			continue;
		CHECK(strcmp(got.body, "words") == 0);
		CHECK(got.send_uuid[0] == '\0' && got.send_mark == 0U && got.send_draft[0] == '\0');
		mb_draft_clear(&got);
	}
}

/* A removed attachment's file goes, and its number is not used again. */
static void
test_numbers(
	void)
{
	struct mb_draft draft;
	struct mb_draft got;
	unsigned first;
	unsigned second;
	unsigned third;
	char name[64];
	int error;

	test_account("d2");
	test_draft_one(&draft, "body", "aaa", &first);
	CHECK(first == 1U);

	/* Removed and saved: the file goes. */
	free(draft.files[0].name);
	free(draft.files[0].type);
	draft.file_count = 0U;
	error = mb_draft_store(account, &draft);
	CHECK(error == 0);
	(void)snprintf(name, sizeof(name), "%s.1", draft.uuid);
	CHECK(!test_exists(name));
	error = mb_draft_new_file(&draft, "b", "", 1U, &second);
	CHECK(error == 0 && second == 2U);
	error = mb_draft_put_file(account, draft.uuid, second, "b", 1U);
	CHECK(error == 0);
	error = mb_draft_store(account, &draft);
	CHECK(error == 0);

	/* Read again, another one. */
	error = mb_draft_read(account, draft.uuid, &got);
	CHECK(error == 0);
	error = mb_draft_new_file(&got, "c", "", 1U, &third);
	CHECK(error == 0 && third == 3U);
	mb_draft_clear(&got);

	/* A file left on the disk that no draft names is not reused either. */
	(void)snprintf(name, sizeof(name), "%s.7", draft.uuid);
	test_write(name, "left");
	error = mb_draft_read(account, draft.uuid, &got);
	CHECK(error == 0 && got.next_number == 8U);
	mb_draft_clear(&got);
	mb_draft_clear(&draft);
}

/* Changes the draft of test_stopped: a new body, its file replaced by another. */
static int
test_change(
	struct mb_draft *draft)
{
	unsigned number;
	int error;

	test_text(&draft->body, "two");
	free(draft->files[0].name);
	free(draft->files[0].type);
	draft->file_count = 0U;
	error = mb_draft_new_file(draft, "b.txt", "text/plain", 4U, &number);
	if (error != 0)
		return error;
	error = mb_draft_put_file(account, draft->uuid, number, "bbbb", 4U);
	if (error != 0)
		return error;
	error = mb_draft_store(account, draft);
	return error;
}

/*
 * Stopping or failing at any step leaves the draft before or the new one,
 * each with its own bytes; a removal leaves it whole or gone.
 */
static void
test_stopped(
	void)
{
	static const char *const points[] = { "open", "write", "sync", "rename", "dirsync", "drop" };
	static const char *const removals[] = { "remove_json", "remove_dirsync", "drop" };
	struct mb_draft draft;
	struct mb_draft got;
	char name[32];
	unsigned point;
	unsigned nth;
	unsigned first;
	unsigned which;
	pid_t child;
	pid_t waited;
	int status;
	int error;
	int old;
	int fresh;

	for (point = 0; point < sizeof(points) / sizeof(points[0]); point++) {
		for (nth = 0; nth < 2U; nth++) {
			for (which = 0; which < 2U; which++) {
				(void)snprintf(name, sizeof(name), "d3-%u-%u-%u", point, nth, which);
				test_account(name);
				test_draft_one(&draft, "one", "aaa", &first);
				point_seen = 0U;
				point_nth = nth;
				if (which == 0U) {
					(void)fflush(stdout);
					child = fork();
					CHECK(child >= 0);
					if (child == 0) {
						kill_point = points[point];
						(void)test_change(&draft);
						_exit(0);
					}
					waited = waitpid(child, &status, 0);
					CHECK(waited == child);
				} else {
					fail_point = points[point];
					fail_error = ENOSPC;
					error = test_change(&draft);
					fail_point = NULL;
					if (strcmp(points[point], "drop") != 0 && point_seen > nth)
						CHECK(error == ENOSPC);
				}
				error = mb_draft_read(account, draft.uuid, &got);
				CHECK(error == 0);
				old = test_is(&got, "one", first, "aaa");
				fresh = test_is(&got, "two", first + 1U, "bbbb");
				CHECK(old || fresh);
				mb_draft_clear(&got);
				mb_draft_clear(&draft);
			}
		}
	}

	/* Removing. */
	for (point = 0; point < sizeof(removals) / sizeof(removals[0]); point++) {
		for (which = 0; which < 2U; which++) {
			(void)snprintf(name, sizeof(name), "d3r-%u-%u", point, which);
			test_account(name);
			test_draft_one(&draft, "one", "aaa", &first);
			point_seen = 0U;
			point_nth = 0U;
			if (which == 0U) {
				(void)fflush(stdout);
				child = fork();
				CHECK(child >= 0);
				if (child == 0) {
					kill_point = removals[point];
					(void)mb_draft_remove(account, draft.uuid);
					_exit(0);
				}
				waited = waitpid(child, &status, 0);
				CHECK(waited == child);
			} else {
				fail_point = removals[point];
				fail_error = ENOSPC;
				(void)mb_draft_remove(account, draft.uuid);
				fail_point = NULL;
			}
			error = mb_draft_read(account, draft.uuid, &got);
			CHECK(error == ENOENT || (error == 0 && test_is(&got, "one", first, "aaa")));
			mb_draft_clear(&got);
			mb_draft_clear(&draft);
		}
	}

	/* A removal that runs leaves nothing; removing again is done. */
	test_account("d3done");
	test_draft_one(&draft, "one", "aaa", &first);
	error = mb_draft_remove(account, draft.uuid);
	CHECK(error == 0 && test_files() == 0U);
	error = mb_draft_remove(account, draft.uuid);
	CHECK(error == 0);
	mb_draft_clear(&draft);
}

/* No account directory, too many drafts, too many or too large files. */
static void
test_limits(
	void)
{
	struct mb_draft draft;
	struct mb_draft got;
	struct stat status;
	char name[64];
	char path[PATH_MAX];
	unsigned number;
	unsigned first;
	unsigned index;
	int error;
	int failed;

	/* The account is not there, and is not made. */
	(void)snprintf(account, sizeof(account), "%s/gone", out_directory);
	mb_draft_init(&draft);
	test_text(&draft.body, "x");
	error = mb_draft_store(account, &draft);
	CHECK(error == ENOENT);
	error = mb_draft_put_file(account, UUID_A, 1U, "x", 1U);
	CHECK(error == ENOENT);
	failed = stat(account, &status);
	CHECK(failed != 0);
	mb_draft_clear(&draft);

	/* 1,000 drafts: no new one, but those there are saved. */
	test_account("d4");
	for (index = 0; index < 1000U; index++) {
		(void)snprintf(name, sizeof(name), "%08x-1111-4111-8111-111111111111.json", index);
		test_write(name, "{\"v\":1,\"saved\":1}");
	}
	mb_draft_init(&draft);
	test_text(&draft.body, "new");
	error = mb_draft_store(account, &draft);
	CHECK(error == EDQUOT);
	mb_draft_clear(&draft);
	error = mb_draft_read(account, "00000001-1111-4111-8111-111111111111", &got);
	CHECK(error == 0);
	test_text(&got.body, "changed");
	error = mb_draft_store(account, &got);
	CHECK(error == 0);
	mb_draft_clear(&got);

	/* A seventeenth file, and more than 25 MiB. */
	test_account("d4files");
	test_draft_one(&draft, "one", "aaa", &first);
	for (index = 1; index < 16U; index++) {
		error = mb_draft_new_file(&draft, "f", "", 1U, &number);
		CHECK(error == 0);
	}
	error = mb_draft_new_file(&draft, "f", "", 1U, &number);
	CHECK(error == EMSGSIZE && draft.file_count == 16U);
	mb_draft_clear(&draft);
	mb_draft_init(&draft);
	error = mb_draft_new_file(&draft, "large", "", (size_t)25 * 1024 * 1024, &number);
	CHECK(error == 0);
	error = mb_draft_new_file(&draft, "one byte more", "", 1U, &number);
	CHECK(error == EMSGSIZE);
	mb_draft_clear(&draft);

	/* A body past 1 MiB is not stored. */
	mb_draft_init(&draft);
	draft.body = malloc(1024U * 1024U + 2U);
	memset(draft.body, 'a', 1024U * 1024U + 1U);
	draft.body[1024U * 1024U + 1U] = '\0';
	error = mb_draft_store(account, &draft);
	CHECK(error == EMSGSIZE);
	mb_draft_clear(&draft);
	(void)path;
}

/* Newest first; a damaged one counted; the sweep keeps what is named or new. */
static void
test_listing(
	void)
{
	struct mb_draft *drafts;
	size_t count;
	size_t damaged;
	int error;

	test_account("d5");
	error = mb_drafts_read(account, &drafts, &count, &damaged);
	CHECK(error == 0 && count == 0U && damaged == 0U);
	test_write(UUID_A ".json", "{\"v\":1,\"saved\":10,\"body\":\"a\"}");
	test_write(UUID_B ".json", "{\"v\":1,\"saved\":30,\"body\":\"b\",\"files\":[{\"n\":1,\"name\":\"x\",\"size\":1}]}");
	test_write(UUID_B ".1", "x");
	test_write(UUID_C ".json", "{\"v\":1,\"saved\":20,\"body\":\"c\"}");
	test_write(UUID_D ".json", "not json");
	test_write("notes.txt", "n");
	test_write(".hidden", "h");
	test_write("11111111.json", "{}");
	error = mb_drafts_read(account, &drafts, &count, &damaged);
	CHECK(error == 0 && count == 3U && damaged == 1U);
	if (count == 3U) {
		CHECK(strcmp(drafts[0].uuid, UUID_B) == 0);
		CHECK(strcmp(drafts[1].uuid, UUID_C) == 0);
		CHECK(strcmp(drafts[2].uuid, UUID_A) == 0);
	}
	mb_drafts_free(drafts, count);

	/* The sweep. */
	test_write(UUID_A ".2", "unnamed, old");
	test_old(UUID_A ".2");
	test_write(UUID_A ".3", "unnamed, new");
	test_old(UUID_B ".1");
	test_write(UUID_D ".1", "of a damaged one");
	test_old(UUID_D ".1");
	test_write(UUID_C ".9", "unnamed, old");
	test_old(UUID_C ".9");
	test_write("55555555-5555-4555-8555-555555555555.1", "of none");
	test_old("55555555-5555-4555-8555-555555555555.1");
	test_write(".tmp-0123456789abcdef", "t");
	test_old(".tmp-0123456789abcdef");
	test_write(".tmp-fedcba9876543210", "t");
	test_old("notes.txt");
	mb_drafts_sweep(account);
	CHECK(!test_exists(UUID_A ".2"));
	CHECK(test_exists(UUID_A ".3"));
	CHECK(test_exists(UUID_B ".1"));
	CHECK(test_exists(UUID_D ".1"));
	CHECK(!test_exists(UUID_C ".9"));
	CHECK(!test_exists("55555555-5555-4555-8555-555555555555.1"));
	CHECK(!test_exists(".tmp-0123456789abcdef"));
	CHECK(test_exists(".tmp-fedcba9876543210"));
	CHECK(test_exists("notes.txt"));
}

/* The state of a draft next to the changes that wait and the records. */
static void
test_state(
	void)
{
	static const struct {
		const char *record;	/* of the send of sent-draft, NULL: no mark */
		unsigned state;
	} sent[] = {
		{ NULL, MB_DRAFT_MINE },
		{ "queued", MB_DRAFT_GOING },
		{ "done", MB_DRAFT_GOING },
		{ "joined", MB_DRAFT_GOING },
		{ "", MB_DRAFT_GOING },		/* a mark whose record is gone */
		{ "discarded", MB_DRAFT_MINE },
	};
	static const struct {
		const char *record;	/* of from_change, NULL: none */
		int waits;
		unsigned state;
		int unsure;
	} taken[] = {
		{ NULL, 1, MB_DRAFT_MOVING, 0 },
		{ "done", 0, MB_DRAFT_GOING, 0 },
		{ "discarded", 0, MB_DRAFT_MINE, 0 },
		{ NULL, 0, MB_DRAFT_MINE, 1 },
		{ "queued", 0, MB_DRAFT_MOVING, 0 },
	};
	struct ol_change changes[2];
	struct mb_draft draft;
	struct ol_batch *batch;
	struct ol_db *db;
	char path[PATH_MAX + 16];
	char key[64];
	char value[64];
	char send_uuid[37];
	char draft_uuid[37];
	unsigned state;
	unsigned record;
	unsigned index;
	int unsure;
	int error;

	test_account("d6");
	(void)snprintf(path, sizeof(path), "%s/data.db", account);
	error = ol_db_open(path, OL_DB_WRITE, &db, NULL);
	CHECK(error == 0);
	memset(changes, 0, sizeof(changes));

	/* Each mark of a send, on a draft of its own. */
	for (index = 0; index < sizeof(sent) / sizeof(sent[0]); index++) {
		(void)snprintf(draft_uuid, sizeof(draft_uuid), "aaaaaaa%u-0000-4000-8000-000000000000", index);
		(void)snprintf(send_uuid, sizeof(send_uuid), "bbbbbbb%u-0000-4000-8000-000000000000", index);
		error = ol_batch_new(&batch);
		CHECK(error == 0);
		if (sent[index].record != NULL) {
			error = mb_sent_draft_put(batch, draft_uuid, send_uuid, 100);
			CHECK(error == 0);
		}
		if (sent[index].record != NULL && sent[index].record[0] != '\0') {
			(void)snprintf(key, sizeof(key), "u/%s", send_uuid);
			(void)snprintf(value, sizeof(value), "{\"state\":\"%s\",\"time\":100}", sent[index].record);
			error = ol_batch_put(batch, key, value, strlen(value));
			CHECK(error == 0);
		}
		error = ol_db_commit(db, batch);
		CHECK(error == 0);
		ol_batch_free(batch);
		mb_draft_init(&draft);
		(void)snprintf(draft.uuid, sizeof(draft.uuid), "%s", draft_uuid);
		state = 99U;
		error = mb_draft_state(db, NULL, 0U, &draft, &state, &unsure);
		CHECK(error == 0 && state == sent[index].state && unsure == 0);
		mb_draft_clear(&draft);
	}

	/* Taken back from a send. */
	for (index = 0; index < sizeof(taken) / sizeof(taken[0]); index++) {
		(void)snprintf(draft_uuid, sizeof(draft_uuid), "ccccccc%u-0000-4000-8000-000000000000", index);
		(void)snprintf(send_uuid, sizeof(send_uuid), "ddddddd%u-0000-4000-8000-000000000000", index);
		if (taken[index].record != NULL) {
			error = ol_batch_new(&batch);
			CHECK(error == 0);
			(void)snprintf(key, sizeof(key), "u/%s", send_uuid);
			(void)snprintf(value, sizeof(value), "{\"state\":\"%s\",\"time\":100}", taken[index].record);
			error = ol_batch_put(batch, key, value, strlen(value));
			CHECK(error == 0);
			error = ol_db_commit(db, batch);
			CHECK(error == 0);
			ol_batch_free(batch);
		}
		mb_draft_init(&draft);
		(void)snprintf(draft.uuid, sizeof(draft.uuid), "%s", draft_uuid);
		(void)snprintf(draft.from_change, sizeof(draft.from_change), "%s", send_uuid);
		(void)snprintf(changes[0].uuid, sizeof(changes[0].uuid), "%s", send_uuid);
		changes[0].op = MB_OP_SEND;
		error = mb_draft_state(db, changes, taken[index].waits ? 1U : 0U, &draft, &state, &unsure);
		CHECK(error == 0 && state == taken[index].state && unsure == taken[index].unsure);
		mb_draft_clear(&draft);
	}

	/* A send of the draft that waits, and one of another. */
	error = ol_json_parse("{\"draft\":\"" UUID_A "\"}", strlen("{\"draft\":\"" UUID_A "\"}"), &changes[1].patch);
	CHECK(error == 0);
	changes[1].op = MB_OP_SEND;
	(void)snprintf(changes[1].uuid, sizeof(changes[1].uuid), "%s", UUID_D);
	mb_draft_init(&draft);
	(void)snprintf(draft.uuid, sizeof(draft.uuid), "%s", UUID_A);
	draft.unsure = 1;
	error = mb_draft_state(db, &changes[1], 1U, &draft, &state, &unsure);
	CHECK(error == 0 && state == MB_DRAFT_GOING);
	(void)snprintf(draft.uuid, sizeof(draft.uuid), "%s", UUID_B);
	error = mb_draft_state(db, &changes[1], 1U, &draft, &state, &unsure);
	CHECK(error == 0 && state == MB_DRAFT_MINE && unsure == 1);

	/* A record that cannot be read is an error, not "never sent". */
	fail_point = "record";
	fail_error = EIO;
	point_seen = 0U;
	point_nth = 0U;
	error = mb_draft_state(db, NULL, 0U, &draft, &state, &unsure);
	fail_point = NULL;
	CHECK(error == EIO);
	mj_free(changes[1].patch);
	mb_draft_clear(&draft);

	/* The records themselves. */
	error = ol_queue_record(db, "bbbbbbb1-0000-4000-8000-000000000000", &record);
	CHECK(error == 0 && record == OL_RECORD_QUEUED);
	error = ol_queue_record(db, "bbbbbbb2-0000-4000-8000-000000000000", &record);
	CHECK(error == 0 && record == OL_RECORD_DONE);
	error = ol_queue_record(db, "bbbbbbb3-0000-4000-8000-000000000000", &record);
	CHECK(error == 0 && record == OL_RECORD_JOINED);
	error = ol_queue_record(db, "bbbbbbb5-0000-4000-8000-000000000000", &record);
	CHECK(error == 0 && record == OL_RECORD_DISCARDED);
	error = ol_queue_record(db, UUID_C, &record);
	CHECK(error == 0 && record == OL_RECORD_NONE);
	ol_db_close(db);
}

/* The mark changes with any byte, name or file, not with a time. */
static void
test_marks(
	void)
{
	/* SHA-256 of nothing, and of "x\n2\n<sha256 of "ab">\n". */
	static const char empty_mark[] = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
	static const char x_mark[] = "70ded5348043c2649e216c987bb0e318636f85c183b24a902777d02b2e414f7a";
	struct mb_prints *prints;
	struct mb_draft draft;
	char mark[65];
	char before[65];
	char path[PATH_MAX];
	char name[64];
	unsigned number;
	struct timespec times[2];
	int error;
	int failed;

	test_account("d7");
	error = mb_drafts_mark(account, mark);
	CHECK(error == 0 && strcmp(mark, empty_mark) == 0);
	test_write("x", "ab");
	test_write(".hidden", "ignored");
	error = mb_drafts_mark(account, mark);
	CHECK(error == 0 && strcmp(mark, x_mark) == 0);

	/* The same gathered in another order. */
	test_write("y", "cd");
	error = mb_drafts_mark(account, before);
	CHECK(error == 0);
	error = mb_prints_new(&prints);
	CHECK(error == 0);
	error = mb_prints_add(prints, "y", "cd", 2U);
	CHECK(error == 0);
	error = mb_prints_add(prints, "x", "ab", 2U);
	CHECK(error == 0);
	error = mb_prints_mark(prints, mark);
	CHECK(error == 0 && strcmp(mark, before) == 0);
	mb_prints_free(prints);

	/* A time only: the same. */
	test_path(path, sizeof(path), "y");
	memset(times, 0, sizeof(times));
	times[0].tv_sec = 1;
	times[1].tv_sec = 1;
	failed = utimensat(AT_FDCWD, path, times, 0);
	CHECK(failed == 0);
	error = mb_drafts_mark(account, mark);
	CHECK(error == 0 && strcmp(mark, before) == 0);

	/* A byte of a draft's text, of its file, a name, a file more or less. */
	test_account("d7b");
	test_draft_one(&draft, "body", "aaa", &number);
	error = mb_drafts_mark(account, before);
	CHECK(error == 0);
	test_text(&draft.body, "bodz");
	error = mb_draft_store(account, &draft);
	CHECK(error == 0);
	error = mb_drafts_mark(account, mark);
	CHECK(error == 0 && strcmp(mark, before) != 0);
	(void)snprintf(name, sizeof(name), "%s.%u", draft.uuid, number);
	(void)snprintf(before, sizeof(before), "%s", mark);
	test_write(name, "aab");
	error = mb_drafts_mark(account, mark);
	CHECK(error == 0 && strcmp(mark, before) != 0);
	(void)snprintf(before, sizeof(before), "%s", mark);
	test_write("z", "");
	error = mb_drafts_mark(account, mark);
	CHECK(error == 0 && strcmp(mark, before) != 0);
	mb_draft_clear(&draft);
}

/* A draft as a message reads back; a field can be taken out of a head. */
static void
test_message(
	void)
{
	struct ml_parsed parsed;
	struct ml_attachment attachment;
	unsigned char data[3] = { 'a', 'b', 'c' };
	static const char head[] =
		"Message-ID: <1@example.com>\r\n"
		"Subject: s\r\n"
		"message-id: <2@example.com>\r\n"
		"\t<folded>\r\n"
		"\r\n"
		"Message-ID: kept in the words\r\n";
	static const char head_without[] =
		"Subject: s\r\n"
		"\r\n"
		"Message-ID: kept in the words\r\n";
	char *raw;
	char *rest;
	size_t length;
	size_t rest_length;
	int error;

	error = ml_compose_draft("\xe5\xb1\xb1\xe7\x94\xb0 <a@example.com>, b", "c\r\nBcc: x@example.com", "two\nlines",
				 "the words\n", "<r@example.com>", NULL, 0U, 0, 1000000000, &raw, &length);
	CHECK(error == 0);
	error = ml_mime_parse(raw, length, &parsed);
	CHECK(error == 0);
	CHECK(strcmp(parsed.to, "\xe5\xb1\xb1\xe7\x94\xb0 <a@example.com>, b") == 0);
	CHECK(strcmp(parsed.cc, "c  Bcc: x@example.com") == 0);
	CHECK(strcmp(parsed.subject, "two lines") == 0);
	CHECK(strncmp(parsed.body, "the words", 9U) == 0);
	CHECK(parsed.message_id[0] == '\0' && parsed.from_address[0] == '\0');
	CHECK(strstr(raw, "\nBcc:") == NULL && strstr(raw, "X-Keiland-Unsure") == NULL);
	CHECK(strstr(raw, "In-Reply-To: <r@example.com>\r\n") != NULL);
	ml_mime_release(&parsed);
	free(raw);

	/* Unsure, empty receivers left out, a file. */
	memset(&attachment, 0, sizeof(attachment));
	(void)snprintf(attachment.name, sizeof(attachment.name), "a.txt");
	attachment.data = data;
	attachment.length = sizeof(data);
	error = ml_compose_draft("", "  ", "s", "w", NULL, &attachment, 1U, 1, 0, &raw, &length);
	CHECK(error == 0);
	CHECK(strncmp(raw, "X-Keiland-Unsure: 1\r\n", 21U) == 0);
	CHECK(strstr(raw, "\nTo:") == NULL && strstr(raw, "\nCc:") == NULL);
	CHECK(strstr(raw, "multipart/mixed") != NULL && strstr(raw, "YWJj") != NULL);
	free(raw);

	/* Without Message-ID: every such field and its continuation, not the words'. */
	error = ml_compose_without(head, strlen(head), "Message-ID", &rest, &rest_length);
	CHECK(error == 0 && strcmp(rest, head_without) == 0 && rest_length == strlen(head_without));
	free(rest);
	error = ml_compose_without("Message-ID: x\nA: 1\n", strlen("Message-ID: x\nA: 1\n"), "message-id", &rest, &rest_length);
	CHECK(error == 0 && strcmp(rest, "A: 1\n") == 0);
	free(rest);
}
