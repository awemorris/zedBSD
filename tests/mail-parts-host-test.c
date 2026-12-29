/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reader of the parts of a message (mailer/parts.c): the
 * leaves of a MIME message, their names, sizes and bytes, the message
 * without its attachments, and the name of a file on a disk.  A message is
 * given as a copy that ends right before a page that cannot be read, so a
 * read past its end stops the program.
 *
 * Run by tests/mail-parts-host-test.sh; the argument is a directory for the
 * files it writes.
 */

#include "userland/desktop/mailer/mail.h"
#include "userland/desktop/mailer/parts.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* The size of the largest attachment of the composed message. */
#define TEST_LARGE		70000U

/* How many failures there were. */
static int test_failures;

/* The directory the test writes its files in. */
static const char *test_directory;

static void check(int condition, const char *label);
static int same_text(const char *left, const char *right);
static char *guarded_copy(const char *bytes, size_t length, void **map, size_t *map_length);
static size_t read_parts(const char *raw, struct ml_part *parts);
static char *written_part(const char *raw, const struct ml_part *part, size_t *length);
static void check_name(const char *headers, const char *expected, const char *label);
static void test_example(void);
static void test_names(void);
static void test_classes(void);
static void test_shapes(void);
static void test_composed(void);
static void test_bytes(void);
static void test_file_names(void);
static void test_truncated(const char *raw);

/*
 * Runs every group of checks and prints the verdict.
 */
int
main(
	int argc,
	char **argv)
{
	/* The directory of the test's files. */
	test_directory = ".";
	if (argc > 1)
		test_directory = argv[1];

	/* Each group of checks. */
	test_example();
	test_names();
	test_classes();
	test_shapes();
	test_composed();
	test_bytes();
	test_file_names();

	/* The verdict. */
	if (test_failures != 0) {
		printf("mail-parts: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mail-parts: PASS\n");
	return 0;
}

/* Records a check that did not hold. */
static void
check(
	int condition,
	const char *label)
{
	/* A check that held says nothing. */
	if (condition)
		return;

	/* A failed one is counted and named. */
	test_failures++;
	printf("FAIL %s\n", label);
}

/* Tells whether two texts are the same. */
static int
same_text(
	const char *left,
	const char *right)
{
	int differs;

	/* Compares them. */
	differs = strcmp(left, right);
	if (differs != 0)
		return 0;

	/* The same. */
	return 1;
}

/* Copies bytes so that they end right before an unreadable page. */
static char *
guarded_copy(
	const char *bytes,
	size_t length,
	void **map,
	size_t *map_length)
{
	size_t page;
	size_t pages;
	char *region;
	char *copy;
	int error;

	/* A region of whole pages with one more that cannot be read. */
	page = (size_t)sysconf(_SC_PAGESIZE);
	pages = (length + page - 1U) / page + 1U;
	region = mmap(NULL, (pages + 1U) * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (region == MAP_FAILED)
		exit(2);
	error = mprotect(region + pages * page, page, PROT_NONE);
	if (error != 0)
		exit(2);

	/* The bytes end where the unreadable page starts. */
	copy = region + pages * page - length;
	if (length != 0U)
		memcpy(copy, bytes, length);
	*map = region;
	*map_length = (pages + 1U) * page;
	return copy;
}

/* Reads the parts of a message given as a text. */
static size_t
read_parts(
	const char *raw,
	struct ml_part *parts)
{
	size_t count;
	int error;

	/* The parts of the whole text. */
	count = 0;
	error = ml_parts_read(raw, strlen(raw), parts, ML_PARTS_MAX, &count);
	check(error == 0, "read");
	return count;
}

/* Writes a part to a file and reads the file back; the caller frees it. */
static char *
written_part(
	const char *raw,
	const struct ml_part *part,
	size_t *length)
{
	char path[1024];
	char *bytes;
	ssize_t got;
	off_t size;
	int descriptor;
	int error;

	/* The file the part goes to. */
	(void)snprintf(path, sizeof(path), "%s/part.bin", test_directory);
	descriptor = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (descriptor < 0)
		exit(2);
	error = ml_part_write(raw, part, descriptor);
	check(error == 0, "write");

	/* What arrived in it. */
	size = lseek(descriptor, 0, SEEK_END);
	bytes = malloc((size_t)size + 1U);
	if (bytes == NULL)
		exit(2);
	(void)lseek(descriptor, 0, SEEK_SET);
	got = read(descriptor, bytes, (size_t)size);
	check(got == (ssize_t)size, "read back");
	bytes[size] = '\0';
	(void)close(descriptor);
	*length = (size_t)size;
	return bytes;
}

/* Checks the name of the file of a message of one part with these header fields. */
static void
check_name(
	const char *headers,
	const char *expected,
	const char *label)
{
	struct ml_part parts[4];
	char raw[4096];
	size_t count;
	int same;
	int error;

	/* The message: a single part that is a file. */
	(void)snprintf(raw, sizeof(raw), "%s\r\nx", headers);
	count = 0;
	error = ml_parts_read(raw, strlen(raw), parts, 4U, &count);
	check(error == 0 && count == 1U, label);
	if (count != 1U)
		return;

	/* The name. */
	check(parts[0].file == 1, label);
	same = same_text(parts[0].name, expected);
	check(same, label);
}

/* M1: the message of the example. */
static void
test_example(void)
{
	static const char raw[] =
		"Subject: t\r\n"
		"MIME-Version: 1.0\r\n"
		"Content-Type: multipart/mixed; boundary=\"b;1\"\r\n"
		"\r\n"
		"--b;1\r\n"
		"Content-Type: text/plain; charset=utf-8\r\n"
		"\r\n"
		"Hello\r\n"
		"--b;1\r\n"
		"Content-Type: application/pdf; name=\"x.pdf\"\r\n"
		"Content-Disposition: attachment; filename*0*=UTF-8''%E4%BC%9A%E8%AD%B0; filename*1*=%E9%8C%B2; filename*2=\".pdf\"\r\n"
		"Content-Transfer-Encoding: base64\r\n"
		"\r\n"
		"SGVsbG8h\r\n"
		"--b;1--\r\n";
	static const char without[] =
		"Subject: t\r\n"
		"MIME-Version: 1.0\r\n"
		"Content-Type: multipart/mixed; boundary=\"b;1\"\r\n"
		"\r\n"
		"--b;1\r\n"
		"Content-Type: text/plain; charset=utf-8\r\n"
		"\r\n"
		"Hello\r\n"
		"--b;1--\r\n";
	static struct ml_part parts[ML_PARTS_MAX];
	const char *first;
	const char *second;
	const char *closing;
	char *bytes;
	char *rest;
	size_t rest_length;
	size_t length;
	size_t count;
	int same;
	int error;

	/* Where the boundary lines are, from the text itself. */
	first = strstr(raw, "--b;1\r\n");
	second = strstr(first + 1, "--b;1\r\n");
	closing = strstr(raw, "--b;1--\r\n");

	/* Two parts. */
	count = read_parts(raw, parts);
	check(count == 2U, "M1 count");
	if (count != 2U)
		return;

	/* The words. */
	same = same_text(parts[0].type, "text/plain");
	check(same, "M1 first type");
	same = same_text(parts[0].charset, "utf-8");
	check(same, "M1 first charset");
	check(parts[0].file == 0 && parts[0].image == 0, "M1 first is words");
	check(parts[0].encoding == 0, "M1 first encoding");
	check(parts[0].start == (size_t)(first - raw), "M1 first start");
	check(parts[0].end == (size_t)(second - raw), "M1 first end");
	check(parts[0].body == (size_t)(strstr(raw, "Hello") - raw), "M1 first body");
	check(parts[0].body_length == 5U, "M1 first body length");
	check(parts[0].size == 5, "M1 first size");

	/* The attachment. */
	same = same_text(parts[1].type, "application/pdf");
	check(same, "M1 second type");
	same = same_text(parts[1].charset, "us-ascii");
	check(same, "M1 second charset");
	check(parts[1].file == 1 && parts[1].image == 0, "M1 second is a file");
	check(parts[1].encoding == 2, "M1 second encoding");
	same = same_text(parts[1].name, "\xe4\xbc\x9a\xe8\xad\xb0\xe9\x8c\xb2.pdf");
	check(same, "M1 second name");
	check(parts[1].start == (size_t)(second - raw), "M1 second start");
	check(parts[1].end == (size_t)(closing - raw), "M1 second end");
	check(parts[1].body == (size_t)(strstr(raw, "SGVsbG8h") - raw), "M1 second body");
	check(parts[1].body_length == 8U, "M1 second body length");
	check(parts[1].size == 6, "M1 second size");

	/* The bytes of the attachment. */
	bytes = written_part(raw, &parts[1], &length);
	check(length == 6U, "M1 written length");
	check(memcmp(bytes, "Hello!", 6U) == 0, "M1 written bytes");
	free(bytes);

	/* The message without its attachment. */
	error = ml_parts_without_files(raw, strlen(raw), &rest, &rest_length);
	check(error == 0, "M1 without");
	if (error != 0)
		return;
	check(rest_length == strlen(without), "M1 without length");
	check(rest_length == strlen(without) && memcmp(rest, without, rest_length) == 0, "M1 without bytes");
	free(rest);
}

/* M2: where a name comes from. */
static void
test_names(void)
{
	static struct ml_part parts[ML_PARTS_MAX];
	static const char two[] =
		"Content-Type: multipart/mixed; boundary=b\r\n"
		"\r\n"
		"--b\r\n"
		"Content-Type: application/octet-stream\r\n"
		"\r\n"
		"a\r\n"
		"--b\r\n"
		"Content-Type: application/octet-stream\r\n"
		"\r\n"
		"b\r\n"
		"--b--\r\n";
	static const char forwarded[] =
		"Content-Type: message/rfc822\r\n"
		"\r\n"
		"Content-Type: multipart/mixed; boundary=in\r\n"
		"\r\n"
		"--in\r\n"
		"\r\n"
		"x\r\n"
		"--in--\r\n";
	size_t count;
	int same;

	/* An encoded word of a Japanese set. */
	check_name("Content-Disposition: attachment; filename=\"=?ISO-2022-JP?B?GyRCMnE1RBsoQi50eHQ=?=\"\r\n",
	    "\xe4\xbc\x9a\xe8\xad\xb0.txt", "M2 encoded word");

	/* A semicolon and a quote inside a quoted value. */
	check_name("Content-Disposition: attachment; filename=\"a;name=b.txt\"\r\n", "a;name=b.txt", "M2 semicolon");
	check_name("Content-Disposition: attachment; filename=\"a\\\"b.txt\"\r\n", "a\"b.txt", "M2 quote");

	/* A number that is missing ends the name. */
	check_name("Content-Disposition: attachment; filename*0=\"a\"; filename*2=\"c\"\r\n", "a", "M2 gap");

	/* The order of the forms. */
	check_name("Content-Disposition: attachment; filename=\"plain.txt\"; filename*=UTF-8''star.txt\r\n", "star.txt", "M2 star first");
	check_name("Content-Disposition: attachment; filename=\"y\"; filename*0=\"x\"\r\n", "x", "M2 continued first");
	check_name("Content-Type: text/plain; name=\"ct.txt\"\r\n", "ct.txt", "M2 type name");
	check_name("Content-Type: application/x; name*=UTF-8''%E4%BC%9A\r\n", "\xe4\xbc\x9a", "M2 type name star");
	check_name("Content-Type: application/x; name=\"no\"\r\nContent-Disposition: attachment; filename=\"yes\"\r\n", "yes", "M2 disposition first");
	check_name("Content-Type: application/x; name=\"other\"\r\nContent-Disposition: attachment\r\n", "other", "M2 type fallback");

	/* A character split between two continuations. */
	check_name("Content-Disposition: attachment; filename*0*=UTF-8''%E4%BC; filename*1*=%9A\r\n", "\xe4\xbc\x9a", "M2 split character");

	/* A Latin set. */
	check_name("Content-Disposition: attachment; filename*=iso-8859-1'fr'caf%E9.txt\r\n", "caf\xc3\xa9.txt", "M2 latin");

	/* Control characters, the marks of direction and broken bytes are left out. */
	check_name("Content-Disposition: attachment; filename*=UTF-8''a%01b%E2%80%AEc%FF%C2%85.txt\r\n", "abc.txt", "M2 cleaned");

	/* No name. */
	check_name("Content-Disposition: attachment\r\n", "Attachment 1", "M2 none");
	check_name("Content-Disposition: attachment; filename*=UTF-8''%01\r\n", "Attachment 1", "M2 nothing left");

	/* Two files without names are numbered. */
	count = read_parts(two, parts);
	check(count == 2U, "M2 two count");
	if (count == 2U) {
		same = same_text(parts[0].name, "Attachment 1");
		check(same, "M2 first number");
		same = same_text(parts[1].name, "Attachment 2");
		check(same, "M2 second number");
	}

	/* A forwarded message is one file that is not entered. */
	count = read_parts(forwarded, parts);
	check(count == 1U, "M2 forwarded count");
	if (count == 1U) {
		check(parts[0].file == 1, "M2 forwarded is a file");
		same = same_text(parts[0].name, "Attachment 1.eml");
		check(same, "M2 forwarded name");
	}
}

/* M3: what is an attachment. */
static void
test_classes(void)
{
	static struct ml_part parts[ML_PARTS_MAX];
	static const char raw[] =
		"Content-Type: multipart/mixed; boundary=m\r\n"
		"\r\n"
		"--m\r\n"
		"Content-Type: multipart/related; boundary=r\r\n"
		"\r\n"
		"--r\r\n"
		"Content-Type: multipart/alternative; boundary=a\r\n"
		"\r\n"
		"--a\r\n"
		"Content-Type: text/plain\r\n"
		"\r\n"
		"words\r\n"
		"--a\r\n"
		"Content-Type: text/html\r\n"
		"\r\n"
		"<p>words</p>\r\n"
		"--a--\r\n"
		"--r\r\n"
		"Content-Type: image/png\r\n"
		"Content-ID: <one@example>\r\n"
		"\r\n"
		"png\r\n"
		"--r--\r\n"
		"--m\r\n"
		"Content-Type: application/pdf\r\n"
		"\r\n"
		"pdf\r\n"
		"--m\r\n"
		"Content-Type: text/plain\r\n"
		"Content-Disposition: attachment; filename=n.txt\r\n"
		"\r\n"
		"note\r\n"
		"--m--\r\n";
	size_t count;
	int same;

	/* Five leaves, two files at the end and one picture. */
	count = read_parts(raw, parts);
	check(count == 5U, "M3 count");
	if (count != 5U)
		return;
	check(parts[0].file == 0 && parts[1].file == 0 && parts[2].file == 0, "M3 words and picture");
	check(parts[3].file == 1 && parts[4].file == 1, "M3 files");
	check(parts[0].image == 0 && parts[1].image == 0 && parts[2].image == 1, "M3 image");
	check(parts[3].image == 0 && parts[4].image == 0, "M3 files are not images");
	same = same_text(parts[2].type, "image/png");
	check(same, "M3 picture type");
	same = same_text(parts[4].name, "n.txt");
	check(same, "M3 named text");

	/* A calendar in the words is not a file; a named text is one. */
	count = read_parts("Content-Type: text/calendar\r\n\r\nx", parts);
	check(count == 1U && parts[0].file == 0, "M3 calendar");
	count = read_parts("Content-Type: text/html; name=page.html\r\n\r\nx", parts);
	check(count == 1U && parts[0].file == 1, "M3 named html");
	count = read_parts("Content-Type: text/plain\r\nContent-Disposition: attachment\r\n\r\nx", parts);
	check(count == 1U && parts[0].file == 1, "M3 attached text");

	/* A picture with a Content-ID that is attached, and one without, are files. */
	count = read_parts("Content-Type: image/png\r\nContent-ID: <a@b>\r\nContent-Disposition: attachment\r\n\r\nx", parts);
	check(count == 1U && parts[0].file == 1 && parts[0].image == 0, "M3 attached picture");
	count = read_parts("Content-Type: image/png\r\n\r\nx", parts);
	check(count == 1U && parts[0].file == 1 && parts[0].image == 0, "M3 bare picture");
}

/* M4: the shapes that a broken or hostile message can have. */
static void
test_shapes(void)
{
	static struct ml_part parts[ML_PARTS_MAX];
	static char deep[8192];
	static char many[32768];
	static const char inner[] =
		"Content-Type: multipart/mixed; boundary=b\r\n"
		"\r\n"
		"--b\r\n"
		"Content-Type: multipart/alternative; boundary=b2\r\n"
		"\r\n"
		"--b2\r\n"
		"\r\n"
		"one\r\n"
		"--b2\r\n"
		"\r\n"
		"two\r\n"
		"--b2--\r\n"
		"--b\r\n"
		"Content-Type: application/x\r\n"
		"\r\n"
		"three\r\n"
		"--b--\r\n";
	static const char cut[] =
		"Content-Type: multipart/mixed; boundary=b\r\n"
		"\r\n"
		"--b\r\n"
		"\r\n"
		"one\r\n"
		"--b\r\n"
		"Content-Type: application/x\r\n"
		"\r\n"
		"two\r\nthree";
	size_t count;
	size_t used;
	unsigned depth;
	unsigned levels;
	unsigned index;
	int error;

	/* One boundary that starts like another. */
	count = read_parts(inner, parts);
	check(count == 3U, "M4 nested count");
	if (count == 3U) {
		check(parts[0].body_length == 3U && parts[1].body_length == 3U, "M4 nested bodies");
		check(parts[2].body_length == 5U && parts[2].file == 1, "M4 last part");
	}

	/* No closing line: the rest is the part. */
	count = read_parts(cut, parts);
	check(count == 2U, "M4 cut count");
	if (count == 2U) {
		check(parts[1].body_length == 10U, "M4 cut body");
		check(parts[1].end == strlen(cut), "M4 cut end");
	}

	/* A multipart without a boundary has nothing inside. */
	count = read_parts("Content-Type: multipart/mixed\r\n\r\n--b\r\n\r\nx\r\n--b--\r\n", parts);
	check(count == 0U, "M4 no boundary");

	/* 201 leaves: 200 are told. */
	used = (size_t)snprintf(many, sizeof(many), "Content-Type: multipart/mixed; boundary=b\r\n\r\n");
	for (index = 0; index < 201U; index++)
		used += (size_t)snprintf(many + used, sizeof(many) - used, "--b\r\n\r\nx\r\n");
	(void)snprintf(many + used, sizeof(many) - used, "--b--\r\n");
	count = read_parts(many, parts);
	check(count == 200U, "M4 many leaves");

	/* Nesting: a leaf 16 deep is told, one 17 deep is not, and 20 deep does no harm. */
	for (levels = 16U; levels <= 20U; levels++) {
		used = 0;
		for (depth = 0; depth < levels; depth++)
			used += (size_t)snprintf(deep + used, sizeof(deep) - used, "Content-Type: multipart/mixed; boundary=d%u\r\n\r\n--d%u\r\n", depth, depth);
		used += (size_t)snprintf(deep + used, sizeof(deep) - used, "\r\nleaf\r\n");
		for (depth = levels; depth > 0U; depth--)
			used += (size_t)snprintf(deep + used, sizeof(deep) - used, "--d%u--\r\n", depth - 1U);
		count = read_parts(deep, parts);
		if (levels == 16U)
			check(count == 1U, "M4 depth 16");
		else
			check(count == 0U, "M4 depth over 16");
	}

	/* A read into fewer slots than there are leaves fills them. */
	count = 0;
	error = ml_parts_read(inner, strlen(inner), parts, 2U, &count);
	check(error == 0 && count == 2U, "M4 capacity");
}

/* M5: what Mail writes can be read again. */
static void
test_composed(void)
{
	static const char *const names[5] = {
		"\xe4\xbc\x9a\xe8\xad\xb0\xe9\x8c\xb2 1.pdf", "a b.txt", "\xe4\xbc\x9a\xe8\xad\xb0\xe9\x8c\xb2 1.pdf", "a b.txt", "a b.txt"
	};
	static const size_t sizes[5] = { 0U, 1U, 2U, 3U, TEST_LARGE };
	static struct ml_part parts[ML_PARTS_MAX];
	static struct ml_attachment attachments[5];
	struct ml_account_config account;
	char *raw;
	char *rest;
	char *bytes;
	char *words;
	char *words_after;
	size_t raw_length;
	size_t rest_length;
	size_t length;
	size_t words_length;
	size_t after_length;
	size_t count;
	size_t index;
	size_t at;
	int same;
	int error;

	/* The attachments, of bytes of every value. */
	memset(&account, 0, sizeof(account));
	(void)snprintf(account.name, sizeof(account.name), "Ben");
	(void)snprintf(account.address, sizeof(account.address), "ben@example.com");
	for (index = 0; index < 5U; index++) {
		(void)snprintf(attachments[index].name, sizeof(attachments[index].name), "%s", names[index]);
		(void)snprintf(attachments[index].type, sizeof(attachments[index].type), "application/octet-stream");
		attachments[index].length = sizes[index];
		attachments[index].data = malloc(sizes[index] + 1U);
		if (attachments[index].data == NULL)
			exit(2);
		for (at = 0; at < sizes[index]; at++)
			attachments[index].data[at] = (unsigned char)((at * 31U + index) & 0xffU);
	}

	/* The message as Mail writes it. */
	error = ml_compose_with(&account, "a@example.com", "", "subject", "line one\nline two\n", NULL, attachments, 5U, (time_t)1800000000, &raw, &raw_length);
	check(error == 0, "M5 compose");
	if (error != 0)
		return;

	/* The words and five files, with their names and bytes. */
	count = 0;
	error = ml_parts_read(raw, raw_length, parts, ML_PARTS_MAX, &count);
	check(error == 0 && count == 6U, "M5 count");
	if (count != 6U)
		return;
	check(parts[0].file == 0, "M5 words");
	for (index = 0; index < 5U; index++) {
		check(parts[index + 1U].file == 1, "M5 is a file");
		same = same_text(parts[index + 1U].name, names[index]);
		check(same, "M5 name");
		check(parts[index + 1U].size == (int64_t)sizes[index], "M5 size");
		bytes = written_part(raw, &parts[index + 1U], &length);
		check(length == sizes[index], "M5 written length");
		check(length == sizes[index] && memcmp(bytes, attachments[index].data, length) == 0, "M5 written bytes");
		free(bytes);
	}

	/* Without the files: no file, the same words. */
	words = written_part(raw, &parts[0], &words_length);
	error = ml_parts_without_files(raw, raw_length, &rest, &rest_length);
	check(error == 0, "M5 without");
	if (error != 0)
		return;
	count = 0;
	error = ml_parts_read(rest, rest_length, parts, ML_PARTS_MAX, &count);
	check(error == 0 && count == 1U, "M5 without count");
	if (count == 1U) {
		check(parts[0].file == 0, "M5 without is words");
		words_after = written_part(rest, &parts[0], &after_length);
		check(after_length == words_length && memcmp(words_after, words, words_length) == 0, "M5 same words");
		free(words_after);
	}

	/* What was allocated. */
	free(words);
	free(rest);
	free(raw);
	for (index = 0; index < 5U; index++)
		free(attachments[index].data);
}

/* M6: the encodings, and messages cut at every length. */
static void
test_bytes(void)
{
	static struct ml_part parts[ML_PARTS_MAX];
	static const char quoted[] =
		"Content-Type: application/x\r\n"
		"Content-Transfer-Encoding: quoted-printable\r\n"
		"\r\n"
		"a=3D=\r\nb=zz=4\r\nc_";
	static const char base64[] =
		"Content-Type: application/x\r\n"
		"Content-Transfer-Encoding: base64\r\n"
		"\r\n"
		"SG Vs\r\nbG*8h\r\n=ignored";
	static const char lone[] =
		"Subject: one file\r\n"
		"Content-Type: application/x;\r\n name=x\r\n"
		"Content-Disposition: attachment\r\n"
		"Content-Transfer-Encoding: base64\r\n"
		"\r\n"
		"SGVsbG8h\r\n";
	static const char lone_without[] =
		"Subject: one file\r\n"
		"\r\n";
	char *bytes;
	char *rest;
	size_t length;
	size_t rest_length;
	size_t count;
	int error;

	/* Quoted-printable: an escape, a soft line break, and what is not an escape. */
	count = read_parts(quoted, parts);
	check(count == 1U, "M6 quoted count");
	if (count == 1U) {
		bytes = written_part(quoted, &parts[0], &length);
		check(length == 12U, "M6 quoted length");
		check(length == 12U && memcmp(bytes, "a=b=zz=4\r\nc_", 12U) == 0, "M6 quoted bytes");
		check(parts[0].size == 12, "M6 quoted size");
		free(bytes);
	}

	/* Base64 with bytes that are not of it, which end at the padding. */
	count = read_parts(base64, parts);
	check(count == 1U, "M6 base64 count");
	if (count == 1U) {
		bytes = written_part(base64, &parts[0], &length);
		check(length == 6U, "M6 base64 length");
		check(length == 6U && memcmp(bytes, "Hello!", 6U) == 0, "M6 base64 bytes");
		check(parts[0].size == 6, "M6 base64 size");
		free(bytes);
	}

	/* A message that is one file keeps only the other header fields. */
	error = ml_parts_without_files(lone, strlen(lone), &rest, &rest_length);
	check(error == 0, "M6 lone");
	if (error == 0) {
		check(rest_length == strlen(lone_without), "M6 lone length");
		check(rest_length == strlen(lone_without) && memcmp(rest, lone_without, rest_length) == 0, "M6 lone bytes");
		free(rest);
	}

	/* Each sample, cut at every length. */
	test_truncated(quoted);
	test_truncated(base64);
	test_truncated(lone);
	test_truncated("Content-Type: multipart/mixed; boundary=\"b;1\"\r\n\r\n--b;1\r\nContent-Type: text/plain\r\nContent-Disposition: attachment; filename*0*=UTF-8''%E4; filename*1=\"a\\\"b\"\r\n\r\nHello\r\n--b;1--\r\n");
	test_truncated("Content-Type: multipart/mixed; boundary=b\n\n--b\n\nq=\n--b\nContent-Transfer-Encoding: quoted-printable\n\nx=4=\n--b--\n");
}

/* Reads, writes and strips a sample cut at every length, each in a guarded copy. */
static void
test_truncated(
	const char *raw)
{
	static struct ml_part parts[ML_PARTS_MAX];
	void *map;
	char *copy;
	char *rest;
	size_t map_length;
	size_t rest_length;
	size_t full;
	size_t length;
	size_t count;
	size_t index;
	int descriptor;
	int error;

	/* The place the parts' bytes are written to. */
	descriptor = open("/dev/null", O_WRONLY);
	if (descriptor < 0)
		exit(2);

	/* Every length from nothing to the whole sample. */
	full = strlen(raw);
	for (length = 0; length <= full; length++) {
		copy = guarded_copy(raw, length, &map, &map_length);
		count = 0;
		error = ml_parts_read(copy, length, parts, ML_PARTS_MAX, &count);
		check(error == 0, "M6 cut read");
		for (index = 0; index < count; index++) {
			error = ml_part_write(copy, &parts[index], descriptor);
			check(error == 0, "M6 cut write");
		}

		/* The message without its files, of the same cut copy. */
		error = ml_parts_without_files(copy, length, &rest, &rest_length);
		check(error == 0, "M6 cut without");
		if (error == 0)
			free(rest);
		(void)munmap(map, map_length);
	}

	(void)close(descriptor);
}

/* M7: the name of a file on a disk. */
static void
test_file_names(void)
{
	char safe[512];
	char long_name[512];
	size_t used;
	size_t index;
	size_t length;
	int error;

	/* Separators, the names of directories, nothing at all, and a line end. */
	error = ml_parts_file_name("../../x", safe, sizeof(safe));
	check(error == 0 && same_text(safe, ".._.._x"), "M7 separators");
	error = ml_parts_file_name("..", safe, sizeof(safe));
	check(error == 0 && same_text(safe, "_"), "M7 dot dot");
	error = ml_parts_file_name("", safe, sizeof(safe));
	check(error == 0 && same_text(safe, "_"), "M7 empty");
	error = ml_parts_file_name("a/b\nc", safe, sizeof(safe));
	check(error == 0 && same_text(safe, "a_bc"), "M7 control");

	/* A long name keeps its ending and stays whole characters. */
	used = 0;
	for (index = 0; index < 100U; index++)
		used += (size_t)snprintf(long_name + used, sizeof(long_name) - used, "\xe4\xbc\x9a");
	(void)snprintf(long_name + used, sizeof(long_name) - used, ".pdf");
	error = ml_parts_file_name(long_name, safe, sizeof(safe));
	length = strlen(safe);
	check(error == 0 && length <= 200U, "M7 long length");
	check(length > 4U && same_text(safe + length - 4U, ".pdf"), "M7 long ending");
	check(length > 4U && (length - 4U) % 3U == 0U, "M7 long whole characters");

	/* A mark of direction goes. */
	error = ml_parts_file_name("a\xe2\x80\xae" "cod.exe", safe, sizeof(safe));
	check(error == 0 && same_text(safe, "acod.exe"), "M7 direction");

	/* A room too small is refused. */
	error = ml_parts_file_name("x", safe, 200U);
	check(error == EINVAL, "M7 small room");
}
