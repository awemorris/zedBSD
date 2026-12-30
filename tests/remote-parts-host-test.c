/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of the parts of Remote Files that need no server: the deadline and
 * cancellation of a call, the errno a program is shown, the rules of names and
 * paths, and the URLs.
 *
 * Run through tests/remote-parts-host-test.sh.
 */

#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/names.h"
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

/*
 * Runs every section and reports the number of failures.
 */
int
main(
	int argc,
	char **argv)
{
	(void)argc;
	(void)argv;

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
