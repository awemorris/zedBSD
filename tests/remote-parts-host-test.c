/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of the parts of Remote Files that need no server: the deadline and
 * cancellation of a call, the errno a program is shown, the rules of names and
 * paths, the URLs, and the node tree, the last also against a plain array that
 * does the same.  With the argument "time" it only measures the eviction of
 * 250,000 nodes.
 *
 * Run through tests/remote-parts-host-test.sh.
 */

#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/names.h"
#include "userland/desktop/remotefiles/node.h"
#include "userland/desktop/remotefiles/target.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * One answer of a backend and the errno a program is to see for it.
 */
struct shown_case {
	int given;
	int shown;
};

/*
 * A URL and what reading it is to give.
 */
struct url_case {
	const char *url;
	int error;
	const char *scheme;
	const char *host;
	unsigned port;
	const char *user;
	const char *domain;
	const char *place;
	const char *folder;
};

/* The entries the model of the random tree holds at most. */
#define MODEL_MOST	1500

/*
 * One node as the model knows it.  parent is an index, -1 for the top and the
 * dropped; alive is 0 once the tree let go of it.
 */
struct model_node {
	uint64_t number;
	int parent;
	char name[4];
	enum rf_kind kind;
	unsigned uses;
	unsigned pinned;
	int alive;
};

/*
 * The model of a tree: an array that is searched from start to end.  Entry 0
 * is the top.
 */
struct model {
	struct model_node nodes[MODEL_MOST];
	int count;
	uint64_t boot;
	uint64_t sequence;
	int freed;
};

/* The data the released nodes had, counted by release_data. */
static int parts_releases;

/* The failures of every section so far; the exit status of the program. */
static int parts_failures;

static void expect_number(const char *what, long long got, long long want);
static void sleep_ms(int milliseconds);
static void test_call_ended(void);
static void test_call_progress(void);
static void test_error_shown(void);
static void expect_text(const char *what, const char *got, const char *want);
static uint64_t random_next(uint64_t *state);
static void test_names(void);
static void test_paths(void);
static void test_folded(void);
static void test_urls(void);
static void test_url_writing(void);
static void test_url_random(void);
static void test_place_random(void);
static void expect_same_place(const char *what, const struct rf_place *got, const struct rf_place *want);
static void random_text(uint64_t *state, char *out, size_t size, const char *alphabet);
static void release_data(void *data);
static struct rf_node *add_node(struct rf_tree *tree, struct rf_node *folder, const char *name, enum rf_kind kind);
static int find_error(struct rf_tree *tree, uint64_t number);
static void expect_path(struct rf_tree *tree, const struct rf_node *node, int error, const char *path);
static void test_tree_rows(void);
static void test_tree_move(void);
static void test_tree_settle(void);
static void test_tree_evict(int report_time);
static void test_tree_random(uint64_t seed, size_t most);
static void model_drop(struct model *model, int index);
static int model_pick(const struct model *model, uint64_t word);
static int model_child(const struct model *model, int folder, const char *name);
static int model_below(const struct model *model, int index, int top);
static int model_attached(const struct model *model, int index);
static int model_has_child(const struct model *model, int index);
static int model_path(const struct model *model, int index, char *path, size_t size);
static void model_settle(struct model *model, struct rf_tree *tree, size_t most);

/*
 * Runs every section and reports the number of failures.
 */
int
main(
	int argc,
	char **argv)
{
	int time_only;

	/* "time" measures the eviction alone, in a build without sanitizers. */
	time_only = 0;
	if (argc > 1)
		time_only = strcmp(argv[1], "time") == 0;
	if (time_only != 0) {
		test_tree_evict(1);
		if (parts_failures != 0)
			return 1;
		return 0;
	}

	/* Runs the sections of the call. */
	test_call_ended();
	test_call_progress();
	test_error_shown();

	/* Runs the sections of names, paths and URLs. */
	test_names();
	test_paths();
	test_folded();
	test_urls();
	test_url_writing();
	test_url_random();
	test_place_random();

	/* Runs the sections of the node tree. */
	test_tree_rows();
	test_tree_move();
	test_tree_settle();
	test_tree_evict(0);
	test_tree_random(0x1ULL, 1000000);
	test_tree_random(0x2ULL, 60);
	test_tree_random(0x3ULL, 1);

	/* Reports the number of failures. */
	if (parts_failures != 0) {
		printf("parts: %d failure(s)\n", parts_failures);
		return 1;
	}

	/* Succeeded: every section passed. */
	printf("parts: all checks passed\n");
	return 0;
}

/* Records a failure when two numbers differ. */
static void
expect_number(
	const char *what,
	long long got,
	long long want)
{
	/* Says which check failed and what it saw. */
	if (got != want) {
		printf("FAIL %s: got %lld, want %lld\n", what, got, want);
		parts_failures++;
	}
}

/* Waits for some milliseconds. */
static void
sleep_ms(
	int milliseconds)
{
	struct timespec wait;

	wait.tv_sec = milliseconds / 1000;
	wait.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	(void)nanosleep(&wait, NULL);
}

/* Checks what ends a call and which of the two ends is seen first. */
static void
test_call_ended(
	void)
{
	struct rf_call call;
	atomic_int given_up;
	int ended;

	/* A new call with time left goes on. */
	atomic_store(&given_up, 0);
	rf_call_begin(&call, &given_up, 60000, 0);
	ended = rf_call_ended(&call);
	expect_number("new call goes on", ended, 0);
	expect_number("new call is sure", call.unsure, 0);
	expect_number("new call has no words", call.detail[0], 0);

	/* Giving it up ends it. */
	atomic_store(&given_up, 1);
	ended = rf_call_ended(&call);
	expect_number("given up", ended, ECANCELED);

	/* A call whose time has passed times out. */
	atomic_store(&given_up, 0);
	rf_call_begin(&call, &given_up, 0, 0);
	ended = rf_call_ended(&call);
	expect_number("deadline passed", ended, ETIMEDOUT);

	/* Given up is seen before the deadline. */
	atomic_store(&given_up, 1);
	ended = rf_call_ended(&call);
	expect_number("given up before timed out", ended, ECANCELED);

	/* A call with nothing that can give it up is only ended by time. */
	rf_call_begin(&call, NULL, 60000, 0);
	ended = rf_call_ended(&call);
	expect_number("no flag goes on", ended, 0);
	rf_call_begin(&call, NULL, 1, 0);
	sleep_ms(5);
	ended = rf_call_ended(&call);
	expect_number("no flag times out", ended, ETIMEDOUT);

	/* A very long timeout does not wrap around into the past. */
	rf_call_begin(&call, NULL, INT64_MAX, 0);
	ended = rf_call_ended(&call);
	expect_number("largest timeout goes on", ended, 0);
}

/* Checks that progress moves the end later, and only with patience. */
static void
test_call_progress(
	void)
{
	struct rf_call call;
	int64_t deadline;
	int ended;

	/* No patience keeps the deadline as it was. */
	rf_call_begin(&call, NULL, 50, 0);
	deadline = call.deadline_ms;
	sleep_ms(5);
	rf_call_progress(&call);
	expect_number("patience 0 keeps the end", call.deadline_ms, deadline);

	/* Patience moves the end to now plus the patience. */
	rf_call_begin(&call, NULL, 20, 60000);
	deadline = call.deadline_ms;
	sleep_ms(30);
	rf_call_progress(&call);
	expect_number("patience moves the end", call.deadline_ms > deadline + 50000, 1);
	ended = rf_call_ended(&call);
	expect_number("moved call goes on", ended, 0);

	/* A patience shorter than what is left never shortens the call. */
	rf_call_begin(&call, NULL, 60000, 10);
	deadline = call.deadline_ms;
	rf_call_progress(&call);
	expect_number("patience never shortens", call.deadline_ms, deadline);
}

/* Checks the errno a program is shown for each answer of a backend. */
static void
test_error_shown(
	void)
{
	static const struct shown_case cases[] = {
		{ 0, 0 },
		{ ENOENT, ENOENT },
		{ ENOTDIR, ENOTDIR },
		{ EISDIR, EISDIR },
		{ EEXIST, EEXIST },
		{ ENOTEMPTY, ENOTEMPTY },
		{ EINVAL, EINVAL },
		{ ENAMETOOLONG, ENAMETOOLONG },
		{ EFBIG, EFBIG },
		{ EROFS, EROFS },
		{ ELOOP, ENOENT },
		{ EACCES, EACCES },
		{ ENOSPC, ENOSPC },
		{ EDQUOT, EDQUOT },
		{ EBUSY, EBUSY },
		{ EOPNOTSUPP, EOPNOTSUPP },
		{ ENOTCONN, ENOTCONN },
		{ ETIMEDOUT, ETIMEDOUT },
		{ ECANCELED, ETIMEDOUT },
		{ EPERM, EIO },
		{ EAGAIN, EIO },
		{ EPROTONOSUPPORT, EIO },
		{ ENOMEM, EIO },
		{ EIO, EIO },
		{ EBADF, EIO },
		{ EPIPE, EIO },
		{ ECONNREFUSED, EIO },
		{ 100000, EIO }
	};
	size_t index;
	int shown;

	/* Every row of the table. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		shown = rf_error_shown(cases[index].given);
		expect_number("error shown", shown, cases[index].shown);
	}
}

/* Records a failure when two texts differ. */
static void
expect_text(
	const char *what,
	const char *got,
	const char *want)
{
	int differ;

	/* Says which check failed and what it saw. */
	differ = strcmp(got, want);
	if (differ != 0) {
		printf("FAIL %s: got \"%s\", want \"%s\"\n", what, got, want);
		parts_failures++;
	}
}

/* Gives the next number of a fixed sequence, so that a failure repeats. */
static uint64_t
random_next(
	uint64_t *state)
{
	uint64_t word;

	/* xorshift64. */
	word = *state;
	word ^= word << 13;
	word ^= word >> 7;
	word ^= word << 17;
	*state = word;

	return word;
}

/* Checks the rules of one name. */
static void
test_names(
	void)
{
	char name[300];
	int error;

	/* The names that are not names. */
	error = rf_name_check("", 255);
	expect_number("empty name", error, EINVAL);
	error = rf_name_check(".", 255);
	expect_number("dot name", error, EINVAL);
	error = rf_name_check("..", 255);
	expect_number("dot dot name", error, EINVAL);
	error = rf_name_check("a/b", 255);
	expect_number("slash name", error, EINVAL);
	error = rf_name_check("/", 255);
	expect_number("only slash", error, EINVAL);

	/* The names that are. */
	error = rf_name_check("...", 255);
	expect_number("three dots", error, 0);
	error = rf_name_check(".hidden", 255);
	expect_number("hidden name", error, 0);
	error = rf_name_check("a b \xe6\x97\xa5\xe6\x9c\xac", 255);
	expect_number("spaces and Japanese", error, 0);
	error = rf_name_check("\xff\xfe", 255);
	expect_number("not UTF-8", error, 0);

	/* The limits of length. */
	memset(name, 'a', 255);
	name[255] = '\0';
	error = rf_name_check(name, 255);
	expect_number("255 bytes", error, 0);
	memset(name, 'a', 256);
	name[256] = '\0';
	error = rf_name_check(name, 255);
	expect_number("256 bytes", error, ENAMETOOLONG);
	error = rf_name_check(name, 100000);
	expect_number("256 bytes, large limit", error, ENAMETOOLONG);
	error = rf_name_check("abcdef", 6);
	expect_number("small limit, fits", error, 0);
	error = rf_name_check("abcdefg", 6);
	expect_number("small limit, over", error, ENAMETOOLONG);
}

/* Checks paths and their joining. */
static void
test_paths(
	void)
{
	static const char *const bad[] = { "/a", "a/", "a//b", "/", ".", "..", "a/./b", "a/../b" };
	char path[4200];
	char out[4200];
	char name[256];
	size_t index;
	size_t at;
	int error;

	/* The top and ordinary paths. */
	error = rf_path_check("");
	expect_number("top path", error, 0);
	error = rf_path_check("a");
	expect_number("one part", error, 0);
	error = rf_path_check("a/b/c");
	expect_number("three parts", error, 0);
	error = rf_path_check("a/..b/b..");
	expect_number("dots inside", error, 0);

	/* The paths that are not paths. */
	for (index = 0; index < sizeof(bad) / sizeof(bad[0]); index++) {
		error = rf_path_check(bad[index]);
		expect_number(bad[index], error, EINVAL);
	}

	/* A part longer than a name. */
	memset(path, 'a', 256);
	path[256] = '\0';
	error = rf_path_check(path);
	expect_number("long part", error, ENAMETOOLONG);

	/* 4095 bytes fit and 4096 do not: parts of 100 "a" and a "/". */
	at = 0;
	while (at < 4096) {
		memset(path + at, 'a', 100);
		at += 100;
		path[at] = '/';
		at++;
	}
	path[4095] = '\0';
	error = rf_path_check(path);
	expect_number("4095 bytes", error, 0);
	path[4095] = 'a';
	path[4096] = '\0';
	error = rf_path_check(path);
	expect_number("4096 bytes", error, ENAMETOOLONG);

	/* Joining. */
	error = rf_path_join("", "a", out, sizeof(out));
	expect_number("join at top", error, 0);
	expect_text("join at top", out, "a");
	error = rf_path_join("a/b", "c", out, sizeof(out));
	expect_number("join", error, 0);
	expect_text("join", out, "a/b/c");
	error = rf_path_join("a", "b/c", out, sizeof(out));
	expect_number("join bad name", error, EINVAL);
	error = rf_path_join("/a", "b", out, sizeof(out));
	expect_number("join bad folder", error, EINVAL);
	error = rf_path_join("abc", "de", out, 7);
	expect_number("join fits exactly", error, 0);
	error = rf_path_join("abc", "de", out, 6);
	expect_number("join one short", error, ENAMETOOLONG);
	memset(name, 'n', 255);
	name[255] = '\0';
	path[4095] = '\0';
	error = rf_path_join(path, name, out, sizeof(out));
	expect_number("join past 4095", error, ENAMETOOLONG);
}

/* Checks the comparison of names that differ only in case. */
static void
test_folded(
	void)
{
	int same;

	/* ASCII. */
	same = rf_name_folded("Readme.TXT", "README.txt");
	expect_number("ascii", same, 1);
	same = rf_name_folded("abc", "abd");
	expect_number("different", same, 0);
	same = rf_name_folded("abc", "abcd");
	expect_number("shorter", same, 0);
	same = rf_name_folded("", "");
	expect_number("empty", same, 1);
	same = rf_name_folded("@", "`");
	expect_number("marks beside the letters", same, 0);

	/* Latin-1: U+00C9 and U+00E9, but not the multiplication and division signs. */
	same = rf_name_folded("\xc3\x89t\xc3\xa9", "\xc3\xa9T\xc3\x89");
	expect_number("latin-1", same, 1);
	same = rf_name_folded("\xc3\x97", "\xc3\xb7");
	expect_number("times and divided", same, 0);
	same = rf_name_folded("\xc5\xb8", "\xc3\xbf");
	expect_number("y with diaeresis", same, 1);

	/* Greek: U+0391 U+03B1, U+038F U+03CE; the final sigma stays its own. */
	same = rf_name_folded("\xce\x91\xce\x8f", "\xce\xb1\xcf\x8e");
	expect_number("greek", same, 1);
	same = rf_name_folded("\xce\xa3", "\xcf\x82");
	expect_number("final sigma", same, 0);
	same = rf_name_folded("\xce\xa3", "\xcf\x83");
	expect_number("sigma", same, 1);

	/* Cyrillic: U+0410 U+0430, U+0401 U+0451, U+04C1 U+04C2. */
	same = rf_name_folded("\xd0\x90\xd0\x81", "\xd0\xb0\xd1\x91");
	expect_number("cyrillic", same, 1);
	same = rf_name_folded("\xd3\x81", "\xd3\x82");
	expect_number("cyrillic odd pair", same, 1);
	same = rf_name_folded("\xd3\x80", "\xd3\x8f");
	expect_number("palochka", same, 1);

	/* Japanese has no case. */
	same = rf_name_folded("\xe3\x81\x82", "\xe3\x82\xa2");
	expect_number("kana", same, 0);

	/* Bytes that are not UTF-8 only equal themselves. */
	same = rf_name_folded("\xff", "\xff");
	expect_number("stray byte", same, 1);
	same = rf_name_folded("\xff", "\xfe");
	expect_number("stray bytes differ", same, 0);
	same = rf_name_folded("\xc3", "\xc3\x83");
	expect_number("cut character", same, 0);
}

/* Checks what reading each URL gives. */
static void
test_urls(
	void)
{
	static const struct url_case cases[] = {
		{ "sftp://user@host:2222/a%20b", 0, "sftp", "host", 2222, "user", "", "", "/a b" },
		{ "sftp://host", 0, "sftp", "host", 0, "", "", "", "" },
		{ "sftp://host/", 0, "sftp", "host", 0, "", "", "", "/" },
		{ "SFTP://host//a//b/", 0, "sftp", "host", 0, "", "", "", "/a/b" },
		{ "sftp://me@example.com@host/x", 0, "sftp", "host", 0, "me@example.com", "", "", "/x" },
		{ "sftp://a;b@host", 0, "sftp", "host", 0, "a;b", "", "", "" },
		{ "sftp://@host", 0, "sftp", "host", 0, "", "", "", "" },
		{ "sftp://[2001:db8::1]:22/", 0, "sftp", "2001:db8::1", 22, "", "", "", "/" },
		{ "sftp://[fe80::1%25eth0]/a", 0, "sftp", "fe80::1%eth0", 0, "", "", "", "/a" },
		{ "sftp://host:65535", 0, "sftp", "host", 65535, "", "", "", "" },
		{ "smb://DOM;user@host/share/dir", 0, "smb", "host", 0, "user", "DOM", "share", "dir" },
		{ "smb://host/share/a/b/", 0, "smb", "host", 0, "", "", "share", "a/b" },
		{ "smb://host/share", 0, "smb", "host", 0, "", "", "share", "" },
		{ "smb://host", 0, "smb", "host", 0, "", "", "", "" },
		{ "smb://host/", 0, "smb", "host", 0, "", "", "", "" },
		{ "smb://DOM;@host/My%20Share", 0, "smb", "host", 0, "", "DOM", "My Share", "" }
	};
	static const char *const bad[] = {
		"sftp://host/a%00b",
		"sftp://ho%00st/",
		"sftp://host/a%2",
		"sftp://host/a%zz",
		"sftp://host/%",
		"sftp://host/a%2Fb",
		"ftp://host/",
		"host/a",
		"sftp:/host",
		"sftp://",
		"sftp:///a",
		"sftp://user@/a",
		"sftp://host:0",
		"sftp://host:65536",
		"sftp://host:99999999999999999999",
		"sftp://host:",
		"sftp://host:22x",
		"sftp://user:pw@host",
		"sftp://user:@host",
		"smb://DOM;user:pw@host/share",
		"sftp://2001:db8::1/",
		"sftp://[2001:db8::1",
		"sftp://[2001:db8::1]x",
		"sftp://[host]",
		"sftp://ho st/"
	};
	struct rf_place place;
	size_t index;
	int error;
	char url[300];
	char long_url[2000];

	/* Every row of the table. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		error = rf_place_read(cases[index].url, &place);
		expect_number(cases[index].url, error, cases[index].error);
		if (error != 0)
			continue;
		expect_text(cases[index].url, place.scheme, cases[index].scheme);
		expect_text(cases[index].url, place.host, cases[index].host);
		expect_number(cases[index].url, place.port, cases[index].port);
		expect_text(cases[index].url, place.user, cases[index].user);
		expect_text(cases[index].url, place.domain, cases[index].domain);
		expect_text(cases[index].url, place.place, cases[index].place);
		expect_text(cases[index].url, place.folder, cases[index].folder);
	}

	/* The URLs that are refused. */
	for (index = 0; index < sizeof(bad) / sizeof(bad[0]); index++) {
		error = rf_place_read(bad[index], &place);
		expect_number(bad[index], error, EINVAL);
	}

	/* A part that does not fit its field. */
	memset(url, 0, sizeof(url));
	strcpy(url, "sftp://");
	memset(url + 7, 'h', 256);
	error = rf_place_read(url, &place);
	expect_number("long host", error, ENAMETOOLONG);
	strcpy(long_url, "sftp://host/");
	memset(long_url + 12, 'p', 1100);
	long_url[1112] = '\0';
	error = rf_place_read(long_url, &place);
	expect_number("long folder", error, ENAMETOOLONG);
}

/* Checks writing places back into URLs. */
static void
test_url_writing(
	void)
{
	struct rf_place place;
	struct rf_target target;
	char url[512];
	int error;

	/* The IPv6 address goes back into brackets. */
	error = rf_place_read("sftp://[2001:db8::1]:22/", &place);
	expect_number("read ipv6", error, 0);
	error = rf_place_write(&place, url, sizeof(url));
	expect_number("write ipv6", error, 0);
	expect_text("write ipv6", url, "sftp://[2001:db8::1]:22/");

	/* Characters of the URL's own are escaped. */
	memset(&place, 0, sizeof(place));
	strcpy(place.scheme, "smb");
	strcpy(place.host, "nas");
	strcpy(place.user, "a b:c@d;e");
	strcpy(place.domain, "WG");
	strcpy(place.place, "My Share");
	strcpy(place.folder, "x#y?/z");
	error = rf_place_write(&place, url, sizeof(url));
	expect_number("write escapes", error, 0);
	expect_text("write escapes", url, "smb://WG;a%20b%3Ac%40d%3Be@nas/My%20Share/x%23y%3F/z");

	/* A folder of SFTP keeps its "/". */
	memset(&place, 0, sizeof(place));
	strcpy(place.scheme, "sftp");
	strcpy(place.host, "host");
	strcpy(place.folder, "/srv/data");
	error = rf_place_write(&place, url, sizeof(url));
	expect_number("write folder", error, 0);
	expect_text("write folder", url, "sftp://host/srv/data");

	/* A buffer that is too small gives nothing. */
	error = rf_place_write(&place, url, 10);
	expect_number("write small", error, ENAMETOOLONG);
	expect_text("write small", url, "");
	error = rf_place_write(&place, url, strlen("sftp://host/srv/data"));
	expect_number("write one short", error, ENAMETOOLONG);
	error = rf_place_write(&place, url, strlen("sftp://host/srv/data") + 1);
	expect_number("write exact", error, 0);

	/* The target points into the place. */
	error = rf_place_read("smb://D;u@h:445/s/f", &place);
	expect_number("read for target", error, 0);
	rf_place_target(&place, NULL, &target);
	expect_text("target host", target.host, "h");
	expect_number("target port", target.port, 445);
	expect_text("target user", target.user, "u");
	expect_text("target domain", target.domain, "D");
	expect_text("target place", target.place, "s");
	expect_text("target folder", target.folder, "f");
	expect_text("target no key", target.key_file, "");
	rf_place_target(&place, "/home/u/.ssh/id", &target);
	expect_text("target key", target.key_file, "/home/u/.ssh/id");
}

/* Reads 100,000 random strings; whatever is accepted is written and read back the same. */
static void
test_url_random(
	void)
{
	static const char alphabet[] = "abzAZ019:/@;[]%2F00 .-_~#?!$&'()*+,=\xc3\xa9\xff\x01";
	static const char *const starts[] = { "", "sftp://", "smb://", "sftp://[", "smb://a@h/" };
	struct rf_place place;
	struct rf_place again;
	char url[128];
	char written[1024];
	uint64_t state;
	uint64_t word;
	size_t start_length;
	int count;
	int error;
	int accepted;

	state = 0x12345678ULL;
	accepted = 0;
	for (count = 0; count < 100000; count++) {
		word = random_next(&state);
		strcpy(url, starts[word % 5U]);
		start_length = strlen(url);
		random_text(&state, url + start_length, 40, alphabet);

		error = rf_place_read(url, &place);
		if (error != 0)
			continue;
		accepted++;

		error = rf_place_write(&place, written, sizeof(written));
		expect_number("random write", error, 0);
		error = rf_place_read(written, &again);
		expect_number(written, error, 0);
		expect_same_place(written, &again, &place);
	}

	printf("parts: %d of 100000 random URLs accepted\n", accepted);
}

/* Writes places made of random text and reads them back. */
static void
test_place_random(
	void)
{
	static const char host_alphabet[] = "abc019.-_~!$&'()*+,;=%\xc3\xa9";
	static const char name_alphabet[] = "abc019 :@;[]%#?/.-\xc3\xa9\xff";
	static const char path_alphabet[] = "abc019 :@;[]%#?.-\xc3\xa9\xff";
	struct rf_place place;
	struct rf_place again;
	char written[8192];
	char piece[24];
	uint64_t state;
	uint64_t word;
	int count;
	int error;
	int smb;

	state = 0x9e3779b9ULL;
	for (count = 0; count < 20000; count++) {
		memset(&place, 0, sizeof(place));
		word = random_next(&state);
		smb = (int)(word & 1U);
		if (smb != 0)
			strcpy(place.scheme, "smb");
		else
			strcpy(place.scheme, "sftp");

		/* A host that is valid: at least one character, no ":" unless it is made an IPv6 one. */
		random_text(&state, place.host, 20, host_alphabet);
		if (place.host[0] == '\0')
			strcpy(place.host, "h");
		if ((word & 2U) != 0)
			strcpy(place.host, "2001:db8::7");
		place.port = (unsigned)((word >> 8) % 65536U);

		random_text(&state, place.user, 20, name_alphabet);
		if (smb != 0) {
			random_text(&state, place.domain, 12, name_alphabet);
			random_text(&state, piece, sizeof(piece), path_alphabet);
			strcpy(place.place, piece);
			if (place.place[0] != '\0') {
				random_text(&state, piece, sizeof(piece), path_alphabet);
				strcpy(place.folder, piece);
			}
		} else {
			random_text(&state, piece, sizeof(piece), path_alphabet);
			if (piece[0] != '\0') {
				strcpy(place.folder, "/");
				strcat(place.folder, piece);
			}
		}

		error = rf_place_write(&place, written, sizeof(written));
		expect_number("place write", error, 0);
		error = rf_place_read(written, &again);
		expect_number(written, error, 0);
		expect_same_place(written, &again, &place);
	}
}

/* Compares every field of two places. */
static void
expect_same_place(
	const char *what,
	const struct rf_place *got,
	const struct rf_place *want)
{
	expect_text(what, got->scheme, want->scheme);
	expect_text(what, got->host, want->host);
	expect_number(what, got->port, want->port);
	expect_text(what, got->user, want->user);
	expect_text(what, got->domain, want->domain);
	expect_text(what, got->place, want->place);
	expect_text(what, got->folder, want->folder);
}

/* Fills out with a random string of up to size - 1 characters of alphabet. */
static void
random_text(
	uint64_t *state,
	char *out,
	size_t size,
	const char *alphabet)
{
	uint64_t word;
	size_t length;
	size_t index;
	size_t choices;

	choices = strlen(alphabet);
	word = random_next(state);
	length = (size_t)(word % size);
	for (index = 0; index < length; index++) {
		word = random_next(state);
		out[index] = alphabet[word % choices];
	}

	out[length] = '\0';
}

/* Counts a release of a node's data. */
static void
release_data(
	void *data)
{
	(void)data;
	parts_releases++;
}

/* Adds a node and checks that it was added. */
static struct rf_node *
add_node(
	struct rf_tree *tree,
	struct rf_node *folder,
	const char *name,
	enum rf_kind kind)
{
	struct rf_node *node;
	int error;

	node = NULL;
	error = rf_tree_add(tree, folder, name, kind, &node);
	expect_number(name, error, 0);
	if (error != 0)
		exit(1);

	return node;
}

/* Gives what finding a number answers. */
static int
find_error(
	struct rf_tree *tree,
	uint64_t number)
{
	struct rf_node *node;
	int error;

	error = rf_tree_find(tree, number, &node);

	return error;
}

/* Checks the path of a node. */
static void
expect_path(
	struct rf_tree *tree,
	const struct rf_node *node,
	int error,
	const char *path)
{
	char got[4200];
	int answer;

	answer = rf_tree_path(tree, node, got, sizeof(got));
	expect_number("path", answer, error);
	if (answer == 0 && error == 0)
		expect_text("path", got, path);
}

/* Checks numbers, finding, adding the same name, paths and dropping. */
static void
test_tree_rows(
	void)
{
	struct rf_tree *tree;
	struct rf_node *top;
	struct rf_node *a;
	struct rf_node *b;
	struct rf_node *c;
	struct rf_node *again;
	struct rf_node *found;
	char name[300];
	char path[4200];
	uint64_t a_number;
	uint64_t c_number;
	int error;
	int count;

	parts_releases = 0;
	error = rf_tree_open(1234, 1000, release_data, &tree);
	expect_number("open", error, 0);
	if (error != 0)
		return;

	/* The top is number 1 of the boot. */
	top = rf_tree_top(tree);
	expect_number("top number", (long long)top->number, (long long)((1234ULL << 32) | 1ULL));
	expect_number("top count", (long long)rf_tree_count(tree), 1);
	expect_path(tree, top, 0, "");

	/* A name added twice is one node. */
	a = add_node(tree, top, "a", RF_KIND_FOLDER);
	b = add_node(tree, a, "b", RF_KIND_FOLDER);
	c = add_node(tree, b, "c", RF_KIND_FILE);
	again = add_node(tree, a, "b", RF_KIND_FOLDER);
	expect_number("same node", again == b, 1);
	expect_number("next number", (long long)c->number, (long long)((1234ULL << 32) | 4ULL));
	expect_number("count", (long long)rf_tree_count(tree), 4);
	expect_path(tree, c, 0, "a/b/c");
	expect_number("child", rf_tree_child(tree, a, "b") == b, 1);
	expect_number("no child", rf_tree_child(tree, a, "c") == NULL, 1);
	error = rf_tree_find(tree, c->number, &found);
	expect_number("find", error, 0);
	expect_number("found it", found == c, 1);
	expect_number("never given", find_error(tree, (1234ULL << 32) | 99ULL), ESTALE);
	expect_number("another boot", find_error(tree, (99ULL << 32) | 1ULL), ESTALE);

	/* Names that no path could carry are refused. */
	error = rf_tree_add(tree, top, "..", RF_KIND_FILE, &found);
	expect_number("add dot dot", error, EINVAL);
	memset(name, 'n', 256);
	name[256] = '\0';
	error = rf_tree_add(tree, top, name, RF_KIND_FILE, &found);
	expect_number("add long", error, ENAMETOOLONG);

	/* A path that does not fit. */
	error = rf_tree_path(tree, c, path, 5);
	expect_number("path too long for buffer", error, ENAMETOOLONG);
	error = rf_tree_path(tree, c, path, 6);
	expect_number("path just fits", error, 0);
	error = rf_tree_path(tree, top, path, 0);
	expect_number("no room for the top", error, ENAMETOOLONG);

	/* The same name of another kind is another node; the old one is held and stays findable. */
	a_number = a->number;
	c_number = c->number;
	c->uses = 1;
	c->data = &parts_releases;
	again = add_node(tree, b, "c", RF_KIND_FOLDER);
	expect_number("new number", again->number != c_number, 1);
	expect_number("old one found", find_error(tree, c_number), 0);
	expect_path(tree, c, ENOENT, "");
	rf_tree_settle(tree);
	expect_number("held stays", find_error(tree, c_number), 0);
	expect_number("held not released", parts_releases, 0);
	c->uses = 0;
	rf_tree_settle(tree);
	expect_number("let go of", find_error(tree, c_number), ESTALE);
	expect_number("data released", parts_releases, 1);

	/* Dropping a folder takes everything below it out. */
	b = rf_tree_child(tree, a, "b");
	again = add_node(tree, b, "d", RF_KIND_FILE);
	again->pinned = 1;
	rf_tree_drop(tree, a);
	expect_path(tree, a, ENOENT, "");
	expect_path(tree, b, ENOENT, "");
	expect_path(tree, again, ENOENT, "");
	expect_number("parent none", again->parent == NULL, 1);
	expect_number("gone by name", rf_tree_child(tree, top, "a") == NULL, 1);
	error = rf_tree_add(tree, a, "x", RF_KIND_FILE, &found);
	expect_number("add into dropped", error, ENOENT);
	rf_tree_drop(tree, a);
	rf_tree_drop(tree, top);
	expect_number("top stays", find_error(tree, top->number), 0);
	rf_tree_settle(tree);
	expect_number("unused folder gone", find_error(tree, a_number), ESTALE);
	expect_number("pinned stays", find_error(tree, again->number), 0);
	again->pinned = 0;
	rf_tree_settle(tree);
	expect_number("count after", (long long)rf_tree_count(tree), 1);

	/* A chain of folders deeper than any path. */
	b = top;
	for (count = 0; count < 5000; count++)
		b = add_node(tree, b, "x", RF_KIND_FOLDER);
	error = rf_tree_path(tree, b, path, sizeof(path));
	expect_number("deep path", error, ENAMETOOLONG);
	again = rf_tree_child(tree, top, "x");
	rf_tree_drop(tree, again);
	rf_tree_settle(tree);
	expect_number("deep drop", (long long)rf_tree_count(tree), 1);

	/* Closing releases the data of what is left, held or not. */
	parts_releases = 0;
	a = add_node(tree, top, "a", RF_KIND_FOLDER);
	a->data = &parts_releases;
	b = add_node(tree, top, "b", RF_KIND_FILE);
	b->data = &parts_releases;
	b->uses = 3;
	rf_tree_drop(tree, b);
	rf_tree_close(tree);
	expect_number("close releases", parts_releases, 2);
}

/* Checks renaming. */
static void
test_tree_move(
	void)
{
	struct rf_tree *tree;
	struct rf_node *top;
	struct rf_node *a;
	struct rf_node *b;
	struct rf_node *c;
	struct rf_node *d;
	struct rf_node *file;
	uint64_t number;
	int error;

	error = rf_tree_open(1, 1000, release_data, &tree);
	expect_number("open", error, 0);
	if (error != 0)
		return;

	top = rf_tree_top(tree);
	a = add_node(tree, top, "a", RF_KIND_FOLDER);
	b = add_node(tree, a, "b", RF_KIND_FOLDER);
	c = add_node(tree, b, "c", RF_KIND_FILE);
	d = add_node(tree, top, "d", RF_KIND_FOLDER);

	/* The nodes below a moved folder keep their numbers and get new paths. */
	number = c->number;
	error = rf_tree_move(tree, a, d, "e");
	expect_number("move folder", error, 0);
	expect_path(tree, c, 0, "d/e/b/c");
	expect_number("number kept", c->number == number, 1);
	expect_number("by name", rf_tree_child(tree, d, "e") == a, 1);
	expect_number("old name free", rf_tree_child(tree, top, "a") == NULL, 1);

	/* Not under itself, and not the top. */
	error = rf_tree_move(tree, d, d, "z");
	expect_number("into itself", error, EINVAL);
	error = rf_tree_move(tree, d, b, "z");
	expect_number("below itself", error, EINVAL);
	error = rf_tree_move(tree, top, d, "z");
	expect_number("the top", error, EINVAL);
	error = rf_tree_move(tree, a, top, "..");
	expect_number("bad name", error, EINVAL);
	error = rf_tree_move(tree, a, d, "e");
	expect_number("same place", error, 0);
	expect_path(tree, a, 0, "d/e");

	/* What had the new name is out of the tree, and stays only while held. */
	file = add_node(tree, top, "f", RF_KIND_FILE);
	file->uses = 1;
	number = file->number;
	error = rf_tree_move(tree, c, top, "f");
	expect_number("onto a file", error, 0);
	expect_number("replaced out", file->parent == NULL, 1);
	expect_path(tree, file, ENOENT, "");
	expect_number("new one by name", rf_tree_child(tree, top, "f") == c, 1);
	rf_tree_settle(tree);
	expect_number("replaced held", find_error(tree, number), 0);
	file->uses = 0;
	rf_tree_settle(tree);
	expect_number("replaced gone", find_error(tree, number), ESTALE);

	/* Moving onto an ancestor of the node: only the rest of the ancestor is dropped. */
	error = rf_tree_move(tree, b, top, "d");
	expect_number("onto an ancestor", error, 0);
	expect_path(tree, b, 0, "d");
	expect_path(tree, d, ENOENT, "");
	expect_path(tree, a, ENOENT, "");

	/* A dropped node or folder cannot be moved or moved into. */
	error = rf_tree_move(tree, a, top, "q");
	expect_number("move dropped", error, ENOENT);
	error = rf_tree_move(tree, b, a, "q");
	expect_number("into dropped", error, ENOENT);

	rf_tree_close(tree);
}

/* Checks what settling lets go of. */
static void
test_tree_settle(
	void)
{
	struct rf_tree *tree;
	struct rf_node *top;
	struct rf_node *folder;
	struct rf_node *held[3];
	struct rf_node *found;
	uint64_t numbers[10];
	char name[16];
	int index;
	int error;

	/* The most counts the top. */
	error = rf_tree_open(1, 5, release_data, &tree);
	expect_number("open", error, 0);
	if (error != 0)
		return;

	top = rf_tree_top(tree);
	for (index = 0; index < 10; index++) {
		(void)snprintf(name, sizeof(name), "f%d", index);
		found = add_node(tree, top, name, RF_KIND_FILE);
		numbers[index] = found->number;
	}

	/* Finding a node makes it the newest, so the next oldest go. */
	error = rf_tree_find(tree, numbers[0], &found);
	expect_number("find oldest", error, 0);
	rf_tree_settle(tree);
	expect_number("down to the most", (long long)rf_tree_count(tree), 5);
	expect_number("used last stays", find_error(tree, numbers[0]), 0);
	expect_number("oldest goes", find_error(tree, numbers[1]), ESTALE);
	expect_number("seventh goes", find_error(tree, numbers[6]), ESTALE);
	expect_number("eighth stays", find_error(tree, numbers[7]), 0);

	/* When everything is held, it goes over the limit and nothing is refused. */
	rf_tree_close(tree);
	error = rf_tree_open(1, 2, release_data, &tree);
	if (error != 0)
		return;
	top = rf_tree_top(tree);
	folder = add_node(tree, top, "dir", RF_KIND_FOLDER);
	held[0] = add_node(tree, folder, "one", RF_KIND_FILE);
	held[1] = add_node(tree, top, "two", RF_KIND_FILE);
	held[2] = add_node(tree, top, "three", RF_KIND_FILE);
	held[0]->uses = 1;
	held[1]->pinned = 1;
	held[2]->uses = 1;
	rf_tree_settle(tree);
	rf_tree_settle(tree);
	expect_number("held stay", (long long)rf_tree_count(tree), 5);
	found = add_node(tree, top, "four", RF_KIND_FILE);
	expect_number("over the limit still adds", found != NULL, 1);

	/* A folder goes only after what is below it. */
	held[0]->uses = 0;
	held[1]->pinned = 0;
	held[2]->uses = 0;
	rf_tree_settle(tree);
	expect_number("down again", (long long)rf_tree_count(tree), 2);

	rf_tree_close(tree);
}

/* Adds 200,000 nodes, then 50,000 more, and lets go of the oldest. */
static void
test_tree_evict(
	int report_time)
{
	struct rf_tree *tree;
	struct rf_node *top;
	struct rf_node *folders[250];
	struct rf_node *node;
	uint64_t *numbers;
	struct timespec start;
	struct timespec finish;
	char name[16];
	double seconds;
	int index;
	int stale;
	int kept;
	int error;

	numbers = malloc(250000U * sizeof(*numbers));
	if (numbers == NULL) {
		expect_number("memory", 1, 0);
		return;
	}

	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	error = rf_tree_open(7, 200000, release_data, &tree);
	expect_number("open", error, 0);
	if (error != 0) {
		free(numbers);
		return;
	}

	top = rf_tree_top(tree);
	for (index = 0; index < 250; index++) {
		(void)snprintf(name, sizeof(name), "d%d", index);
		folders[index] = add_node(tree, top, name, RF_KIND_FOLDER);
	}

	/* The first 199,749 files fill the tree with its top and folders; every 400th of the oldest is held. */
	for (index = 0; index < 199749; index++) {
		(void)snprintf(name, sizeof(name), "f%d", index);
		node = add_node(tree, folders[index % 250], name, RF_KIND_FILE);
		numbers[index] = node->number;
		if (index < 20000 && index % 400 == 0)
			node->uses = 1;
	}
	rf_tree_settle(tree);
	expect_number("full", (long long)rf_tree_count(tree), 200000);

	/* 50,000 more push out the oldest 50,000 that nothing holds. */
	for (index = 199749; index < 249749; index++) {
		(void)snprintf(name, sizeof(name), "f%d", index);
		node = add_node(tree, folders[index % 250], name, RF_KIND_FILE);
		numbers[index] = node->number;
	}
	rf_tree_settle(tree);
	expect_number("settled to the most", (long long)rf_tree_count(tree), 200000);
	(void)clock_gettime(CLOCK_MONOTONIC, &finish);

	/* The held ones stay; the oldest others are ESTALE; the newest stay. */
	stale = 0;
	kept = 0;
	for (index = 0; index < 20000; index++) {
		error = find_error(tree, numbers[index]);
		if (index % 400 == 0) {
			expect_number("held kept", error, 0);
			kept++;
		} else {
			expect_number("old one stale", error, ESTALE);
			stale++;
		}
		if (parts_failures != 0)
			break;
	}
	expect_number("newest kept", find_error(tree, numbers[249748]), 0);

	rf_tree_close(tree);
	free(numbers);

	seconds = (double)(finish.tv_sec - start.tv_sec);
	seconds += (double)(finish.tv_nsec - start.tv_nsec) / 1e9;
	if (report_time != 0)
		printf("parts: 250000 nodes added and 50000 let go of in %.3f s (%d old ones stale, %d held kept)\n", seconds, stale, kept);
}

/* Drops an entry of the model and all below it. */
static void
model_drop(
	struct model *model,
	int index)
{
	int other;

	for (other = 1; other < model->count; other++) {
		if (model->nodes[other].alive != 0 && model->nodes[other].parent == index)
			model_drop(model, other);
	}

	model->nodes[index].parent = -1;
}

/* Picks an entry the tree has not let go of, from a random word; the top always is one. */
static int
model_pick(
	const struct model *model,
	uint64_t word)
{
	int index;

	index = (int)(word % (uint64_t)model->count);
	while (model->nodes[index].alive == 0)
		index = (index + 1) % model->count;

	return index;
}

/* Finds the entry of a name in a folder, -1 when there is none. */
static int
model_child(
	const struct model *model,
	int folder,
	const char *name)
{
	int index;
	int differ;

	for (index = 1; index < model->count; index++) {
		if (model->nodes[index].alive == 0 || model->nodes[index].parent != folder)
			continue;
		differ = strcmp(model->nodes[index].name, name);
		if (differ == 0)
			return index;
	}

	return -1;
}

/* Tells whether index is top or below it. */
static int
model_below(
	const struct model *model,
	int index,
	int top)
{
	while (index >= 0) {
		if (index == top)
			return 1;
		index = model->nodes[index].parent;
	}

	return 0;
}

/* Tells whether an entry is in the tree. */
static int
model_attached(
	const struct model *model,
	int index)
{
	if (index == 0)
		return 1;
	if (model->nodes[index].parent >= 0)
		return 1;

	return 0;
}

/* Tells whether an entry of the tree has a child in it. */
static int
model_has_child(
	const struct model *model,
	int index)
{
	int other;

	for (other = 1; other < model->count; other++) {
		if (model->nodes[other].alive != 0 && model->nodes[other].parent == index)
			return 1;
	}

	return 0;
}

/* Writes the path of an entry of the tree. */
static int
model_path(
	const struct model *model,
	int index,
	char *path,
	size_t size)
{
	char above[4200];

	if (index == 0) {
		path[0] = '\0';
		return 0;
	}
	if (model->nodes[index].parent < 0)
		return ENOENT;

	(void)model_path(model, model->nodes[index].parent, above, sizeof(above));
	if (above[0] == '\0')
		(void)snprintf(path, size, "%s", model->nodes[index].name);
	else
		(void)snprintf(path, size, "%.3000s/%s", above, model->nodes[index].name);

	return 0;
}

/* Settles the tree and brings the model up to what the tree let go of. */
static void
model_settle(
	struct model *model,
	struct rf_tree *tree,
	size_t most)
{
	int index;
	int error;
	int attached;
	int alive;
	int detached_unheld;
	int held;

	rf_tree_settle(tree);

	/* What is out of the tree and not held is gone. */
	for (index = 1; index < model->count; index++) {
		if (model->nodes[index].alive == 0)
			continue;
		held = model->nodes[index].uses != 0 || model->nodes[index].pinned != 0;
		detached_unheld = model->nodes[index].parent < 0 && held == 0;
		error = find_error(tree, model->nodes[index].number);
		if (detached_unheld != 0) {
			expect_number("dropped unheld is gone", error, ESTALE);
			model->nodes[index].alive = 0;
		} else if (error != 0) {
			/* Only an unheld leaf of a tree over its limit may go. */
			expect_number("evicted is stale", error, ESTALE);
			expect_number("evicted is not held", held, 0);
			model->nodes[index].alive = 0;
			model->nodes[index].parent = -1;
		}
	}

	/* What is left in the tree stands on folders that are left. */
	attached = 1;
	alive = 1;
	for (index = 1; index < model->count; index++) {
		if (model->nodes[index].alive == 0)
			continue;
		alive++;
		if (model->nodes[index].parent < 0)
			continue;
		attached++;
		expect_number("folder of a survivor survives",
			      model->nodes[model->nodes[index].parent].alive, 1);
	}
	expect_number("count", (long long)rf_tree_count(tree), alive);

	/* A tree over its limit has no unheld leaf left. */
	if ((size_t)attached > most) {
		for (index = 1; index < model->count; index++) {
			if (model->nodes[index].alive == 0 || model->nodes[index].parent < 0)
				continue;
			held = model->nodes[index].uses != 0 || model->nodes[index].pinned != 0;
			if (held != 0)
				continue;
			error = model_has_child(model, index);
			expect_number("over the limit, only held leaves stay", error, 1);
		}
	}
}

/*
 * Does 100,000 random operations on a tree and a plain array, and compares.
 * With a small most, settling lets go of nodes; which of the unheld ones is
 * not compared, only the rules it keeps.
 */
static void
test_tree_random(
	uint64_t seed,
	size_t most)
{
	static const char *const names[] = { "a", "b", "c", "d", "e", "f", "g", "h" };
	struct model *model;
	struct rf_tree *tree;
	struct rf_node *top;
	struct rf_node *node;
	struct rf_node *folder;
	char path[4200];
	char want[4200];
	uint64_t state;
	uint64_t word;
	const char *name;
	enum rf_kind kind;
	int operation;
	int count;
	int index;
	int into;
	int existing;
	int error;
	int want_error;
	int failures_before;
	int slot;

	model = calloc(1, sizeof(*model));
	if (model == NULL) {
		expect_number("memory", 1, 0);
		return;
	}

	error = rf_tree_open(5, most, release_data, &tree);
	expect_number("open", error, 0);
	if (error != 0) {
		free(model);
		return;
	}

	top = rf_tree_top(tree);
	model->boot = 5ULL << 32;
	model->sequence = 2;
	model->count = 1;
	model->nodes[0].number = top->number;
	model->nodes[0].alive = 1;
	model->nodes[0].parent = -1;
	model->nodes[0].kind = RF_KIND_FOLDER;

	state = seed * 0x2545f4914f6cdd1dULL;
	failures_before = parts_failures;
	for (count = 0; count < 100000; count++) {
		/* Stops after the first few differences, which are the telling ones. */
		if (parts_failures > failures_before + 5)
			break;

		word = random_next(&state);
		operation = (int)(word % 16U);
		index = model_pick(model, word >> 8);
		into = model_pick(model, word >> 24);
		name = names[(word >> 40) % 8U];
		kind = RF_KIND_FOLDER;

		/* A change of kind drops a part of the tree, so it is rare. */
		if (((word >> 48) & 15U) == 0)
			kind = RF_KIND_FILE;

		error = rf_tree_find(tree, model->nodes[index].number, &node);
		expect_number("find entry", error, 0);
		if (error != 0)
			continue;
		error = rf_tree_find(tree, model->nodes[into].number, &folder);
		expect_number("find folder", error, 0);
		if (error != 0)
			continue;

		switch (operation) {
		case 0:
		case 1:
		case 2:
		case 3:
		case 4:
		case 5:
			/* Adds a name, reusing a slot the tree let go of when the array is full. */
			slot = model->count;
			if (slot == MODEL_MOST) {
				for (slot = 1; slot < MODEL_MOST; slot++) {
					if (model->nodes[slot].alive == 0)
						break;
				}
				if (slot == MODEL_MOST)
					break;
			}
			want_error = 0;
			if (model_attached(model, into) == 0)
				want_error = ENOENT;
			existing = -1;
			if (want_error == 0)
				existing = model_child(model, into, name);
			error = rf_tree_add(tree, folder, name, kind, &node);
			expect_number("add answer", error, want_error);
			if (error != 0)
				break;
			if (existing >= 0 && model->nodes[existing].kind == kind) {
				expect_number("same node", (long long)node->number, (long long)model->nodes[existing].number);
				break;
			}
			if (existing >= 0)
				model_drop(model, existing);
			expect_number("new number", (long long)node->number, (long long)(model->boot | model->sequence));
			model->sequence++;
			model->nodes[slot].number = node->number;
			model->nodes[slot].parent = into;
			(void)snprintf(model->nodes[slot].name, sizeof(model->nodes[slot].name), "%s", name);
			model->nodes[slot].kind = kind;
			model->nodes[slot].uses = 0;
			model->nodes[slot].pinned = 0;
			model->nodes[slot].alive = 1;
			if (slot == model->count)
				model->count++;
			break;

		case 6:
			/* A drop takes a whole part of the tree, so only one in eight is done. */
			if (((word >> 56) & 7U) != 0)
				break;
			rf_tree_drop(tree, node);
			if (index != 0 && model_attached(model, index) != 0)
				model_drop(model, index);
			break;

		case 7:
			want_error = 0;
			if (index == 0)
				want_error = EINVAL;
			else if (model_attached(model, index) == 0 || model_attached(model, into) == 0)
				want_error = ENOENT;
			else if (model_below(model, into, index) != 0)
				want_error = EINVAL;
			error = rf_tree_move(tree, node, folder, name);
			expect_number("move answer", error, want_error);
			if (error != 0)
				break;
			existing = model_child(model, into, name);
			if (existing == index)
				break;
			model->nodes[index].parent = -1;
			if (existing >= 0)
				model_drop(model, existing);
			model->nodes[index].parent = into;
			(void)snprintf(model->nodes[index].name, sizeof(model->nodes[index].name), "%s", name);
			break;

		case 8:
			want_error = model_path(model, index, want, sizeof(want));
			error = rf_tree_path(tree, node, path, sizeof(path));
			expect_number("path answer", error, want_error);
			if (error == 0 && want_error == 0)
				expect_text("path", path, want);
			break;

		case 9:
			existing = model_child(model, into, name);
			node = rf_tree_child(tree, folder, name);
			if (existing < 0)
				expect_number("no child", node == NULL, 1);
			else if (node == NULL)
				expect_number("child there", 0, 1);
			else
				expect_number("child", (long long)node->number, (long long)model->nodes[existing].number);
			break;

		case 10:
			node->uses++;
			model->nodes[index].uses++;
			break;

		case 11:
			if (node->uses != 0) {
				node->uses--;
				model->nodes[index].uses--;
			}
			break;

		case 12:
			node->pinned++;
			model->nodes[index].pinned++;
			break;

		case 13:
			if (node->pinned != 0) {
				node->pinned--;
				model->nodes[index].pinned--;
			}
			break;

		case 14:
			if (((word >> 56) & 3U) == 0)
				model_settle(model, tree, most);
			break;

		default:
			/* Lets everything held go, so that settling has something to do. */
			node->uses = 0;
			node->pinned = 0;
			model->nodes[index].uses = 0;
			model->nodes[index].pinned = 0;
			break;
		}
	}

	rf_tree_close(tree);
	free(model);
}
