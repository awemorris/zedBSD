/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of unbounded line reading, match-before-copy lookups, strict ID
 * parsing, and dynamic per-thread result buffers in src/libc/account.c.
 *
 * Build and run with tests/account-long-line-host-test.sh.
 */

#include <errno.h>
#include <grp.h>
#include <pthread.h>
#include <pwd.h>
#include <shadow.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

/* The account functions under test, renamed by the build script. */
int zed_getpwnam_r(const char *name, struct passwd *entry, char *buffer, size_t size, struct passwd **result);
int zed_getpwuid_r(uid_t uid, struct passwd *entry, char *buffer, size_t size, struct passwd **result);
struct passwd *zed_getpwnam(const char *name);
struct passwd *zed_getpwuid(uid_t uid);
void zed_setpwent(void);
struct passwd *zed_getpwent(void);
void zed_endpwent(void);
int zed_getgrnam_r(const char *name, struct group *entry, char *buffer, size_t size, struct group **result);
int zed_getgrgid_r(gid_t gid, struct group *entry, char *buffer, size_t size, struct group **result);
struct group *zed_getgrnam(const char *name);
struct group *zed_getgrgid(gid_t gid);
void zed_setgrent(void);
struct group *zed_getgrent(void);
void zed_endgrent(void);
int zed_initgroups(const char *user, gid_t primary);
int zed_getspnam_r(const char *name, struct spwd *entry, char *buffer, size_t size, struct spwd **result);
struct spwd *zed_getspnam(const char *name);
void zed_setspent(void);
struct spwd *zed_getspent(void);
void zed_endspent(void);
void __account_thread_exit(void);

/* In-memory file data (length-tracked so embedded NUL bytes can be tested). */
static const char *test_passwd_data;
static size_t test_passwd_len;
static const char *test_group_data;
static size_t test_group_len;
static const char *test_shadow_data;
static size_t test_shadow_len;

/* Allocation failure injection toggle (0 = normal, >0 = fail next allocs). */
static int test_fail_alloc;

/* Recorded supplementary groups passed to test_setgroups(). */
static gid_t recorded_groups[32];
static size_t recorded_group_count;

/* Test counters. */
static int test_checks;
static int test_failures;

/* Interposed allocator for account.c to exercise ENOMEM handling. */
void *
test_malloc(
	size_t size)
{
	if (test_fail_alloc > 0) {
		test_fail_alloc--;
		errno = ENOMEM;
		return NULL;
	}
	return malloc(size);
}

/* Interposed reallocator for account.c to exercise ENOMEM handling. */
void *
test_realloc(
	void *ptr,
	size_t size)
{
	if (test_fail_alloc > 0) {
		test_fail_alloc--;
		errno = ENOMEM;
		return NULL;
	}
	return realloc(ptr, size);
}

/* Serves an in-memory FILE* containing the exact test bytes (including NULs). */
FILE *
test_fopen(
	const char *path,
	const char *mode)
{
	FILE *stream;
	const char *data;
	size_t len;

	(void)mode;
	if (strcmp(path, "/etc/passwd") == 0) {
		data = test_passwd_data;
		len = test_passwd_len;
	} else if (strcmp(path, "/etc/group") == 0) {
		data = test_group_data;
		len = test_group_len;
	} else if (strcmp(path, "/etc/shadow") == 0) {
		data = test_shadow_data;
		len = test_shadow_len;
	} else {
		errno = ENOENT;
		return NULL;
	}

	stream = tmpfile();
	if (stream == NULL)
		return NULL;
	if (len > 0U && fwrite(data, 1U, len, stream) != len) {
		fclose(stream);
		return NULL;
	}
	rewind(stream);
	return stream;
}

/* Captures the supplementary group list installed by initgroups(). */
int
test_setgroups(
	size_t count,
	const gid_t *list)
{
	size_t i;

	recorded_group_count = count;
	if (recorded_group_count > 32U)
		recorded_group_count = 32U;
	for (i = 0; i < recorded_group_count; i++)
		recorded_groups[i] = list[i];
	return 0;
}

/* Sets a NUL-terminated string as the current test database content. */
static void
set_passwd_str(
	const char *text)
{
	test_passwd_data = text;
	test_passwd_len = strlen(text);
}

static void
set_group_str(
	const char *text)
{
	test_group_data = text;
	test_group_len = strlen(text);
}

static void
set_shadow_str(
	const char *text)
{
	test_shadow_data = text;
	test_shadow_len = strlen(text);
}

/* Records one check outcome. */
static void
check(
	const char *label,
	int condition)
{
	test_checks++;
	if (condition)
		return;
	test_failures++;
	printf("FAIL: %s\n", label);
}

/* Checks whether a GID was passed to test_setgroups(). */
static int
recorded_has_gid(
	gid_t gid)
{
	size_t i;

	for (i = 0; i < recorded_group_count; i++) {
		if (recorded_groups[i] == gid)
			return 1;
	}
	return 0;
}

/* Checks whether a member name appears in a group's gr_mem list. */
static int
group_has_member(
	const struct group *gr,
	const char *member)
{
	size_t i;

	if (gr == NULL || gr->gr_mem == NULL)
		return 0;
	for (i = 0; gr->gr_mem[i] != NULL; i++) {
		if (strcmp(gr->gr_mem[i], member) == 0)
			return 1;
	}
	return 0;
}

/* Builds a passwd line of exact total length (excluding trailing newline). */
static char *
build_passwd_line(
	size_t body_len,
	const char *name,
	unsigned uid,
	int add_newline)
{
	char prefix[64];
	char suffix[64];
	size_t prefix_len;
	size_t suffix_len;
	size_t pad_len;
	char *out;

	snprintf(prefix, sizeof(prefix), "%s:x:%u:%u:", name, uid, uid);
	snprintf(suffix, sizeof(suffix), ":/home/%s:/bin/sh", name);
	prefix_len = strlen(prefix);
	suffix_len = strlen(suffix);
	pad_len = body_len - prefix_len - suffix_len;

	out = (char *)malloc(body_len + 2U);
	if (out == NULL)
		return NULL;
	memcpy(out, prefix, prefix_len);
	memset(out + prefix_len, 'a', pad_len);
	memcpy(out + prefix_len + pad_len, suffix, suffix_len);
	if (add_newline) {
		out[body_len] = '\n';
		out[body_len + 1U] = '\0';
	} else {
		out[body_len] = '\0';
	}
	return out;
}

/* Builds a group line of exact body length with a chosen final member. */
static char *
build_group_line(
	size_t body_len,
	const char *name,
	unsigned gid,
	const char *last_member,
	int add_newline)
{
	char prefix[64];
	char suffix[64];
	size_t prefix_len;
	size_t suffix_len;
	size_t pad_len;
	char *out;

	snprintf(prefix, sizeof(prefix), "%s:x:%u:", name, gid);
	snprintf(suffix, sizeof(suffix), ",%s", last_member);
	prefix_len = strlen(prefix);
	suffix_len = strlen(suffix);
	pad_len = body_len - prefix_len - suffix_len;

	out = (char *)malloc(body_len + 2U);
	if (out == NULL)
		return NULL;
	memcpy(out, prefix, prefix_len);
	memset(out + prefix_len, 'm', pad_len);
	memcpy(out + prefix_len + pad_len, suffix, suffix_len);
	if (add_newline) {
		out[body_len] = '\n';
		out[body_len + 1U] = '\0';
	} else {
		out[body_len] = '\0';
	}
	return out;
}

/* Builds a shadow line of exact body length. */
static char *
build_shadow_line(
	size_t body_len,
	const char *name,
	int add_newline)
{
	char prefix[64];
	const char *suffix;
	size_t prefix_len;
	size_t suffix_len;
	size_t pad_len;
	char *out;

	snprintf(prefix, sizeof(prefix), "%s:", name);
	suffix = ":1:0:99999:7:::";
	prefix_len = strlen(prefix);
	suffix_len = strlen(suffix);
	pad_len = body_len - prefix_len - suffix_len;

	out = (char *)malloc(body_len + 2U);
	if (out == NULL)
		return NULL;
	memcpy(out, prefix, prefix_len);
	memset(out + prefix_len, 'h', pad_len);
	memcpy(out + prefix_len + pad_len, suffix, suffix_len);
	if (add_newline) {
		out[body_len] = '\n';
		out[body_len + 1U] = '\0';
	} else {
		out[body_len] = '\0';
	}
	return out;
}

/* Tests 1023, 1024, 1025 byte, and 64 KiB lines plus a normal line after 64 KiB. */
static void
test_long_lines_and_boundaries(
	void)
{
	static const size_t lengths[4] = { 1023U, 1024U, 1025U, 65536U };
	char *pw_file;
	char *gr_file;
	char *sp_file;
	char *line;
	char *big_work;
	char small_work[128];
	struct passwd pw;
	struct passwd *pw_res;
	struct group gr;
	struct group *gr_res;
	struct spwd sp;
	struct spwd *sp_res;
	size_t i;
	size_t pos;
	int error;

	pw_file = (char *)calloc(1U, 100000U);
	gr_file = (char *)calloc(1U, 100000U);
	sp_file = (char *)calloc(1U, 100000U);
	big_work = (char *)malloc(131072U);

	/* Builds passwd, group, and shadow databases containing all four boundary lengths. */
	pos = 0;
	for (i = 0; i < 4U; i++) {
		char name[32];

		snprintf(name, sizeof(name), "u%zu", lengths[i]);
		line = build_passwd_line(lengths[i], name, (unsigned)(1000U + i), 1);
		memcpy(pw_file + pos, line, strlen(line));
		pos += strlen(line);
		free(line);
	}
	strcpy(pw_file + pos, "after64k:x:2000:2000::/home/after64k:/bin/sh\n");

	pos = 0;
	for (i = 0; i < 4U; i++) {
		char name[32];
		char member[32];

		snprintf(name, sizeof(name), "g%zu", lengths[i]);
		snprintf(member, sizeof(member), "enduser%zu", lengths[i]);
		line = build_group_line(lengths[i], name, (unsigned)(3000U + i), member, 1);
		memcpy(gr_file + pos, line, strlen(line));
		pos += strlen(line);
		free(line);
	}
	strcpy(gr_file + pos, "gafter64k:x:4000:enduser65536\n");

	pos = 0;
	for (i = 0; i < 4U; i++) {
		char name[32];

		snprintf(name, sizeof(name), "s%zu", lengths[i]);
		line = build_shadow_line(lengths[i], name, 1);
		memcpy(sp_file + pos, line, strlen(line));
		pos += strlen(line);
		free(line);
	}
	strcpy(sp_file + pos, "safter64k:*:1:0:99999:7:::\n");

	set_passwd_str(pw_file);
	set_group_str(gr_file);
	set_shadow_str(sp_file);

	/* Verifies every length (1023, 1024, 1025, 64 KiB) via _r and non-_r lookups. */
	for (i = 0; i < 4U; i++) {
		char name[32];
		char member[32];

		snprintf(name, sizeof(name), "u%zu", lengths[i]);
		error = zed_getpwnam_r(name, &pw, big_work, 131072U, &pw_res);
		check("passwd _r reads long line", error == 0 && pw_res != NULL && pw.pw_uid == (uid_t)(1000U + i));
		pw_res = zed_getpwnam(name);
		check("getpwnam grows buffer for long line", pw_res != NULL && pw_res->pw_uid == (uid_t)(1000U + i));

		snprintf(name, sizeof(name), "g%zu", lengths[i]);
		snprintf(member, sizeof(member), "enduser%zu", lengths[i]);
		error = zed_getgrnam_r(name, &gr, big_work, 131072U, &gr_res);
		check("group _r reads long line and last member",
		      error == 0 && gr_res != NULL && group_has_member(gr_res, member));
		gr_res = zed_getgrnam(name);
		check("getgrnam grows buffer for long line",
		      gr_res != NULL && group_has_member(gr_res, member));

		snprintf(name, sizeof(name), "s%zu", lengths[i]);
		error = zed_getspnam_r(name, &sp, big_work, 131072U, &sp_res);
		check("shadow _r reads long line", error == 0 && sp_res != NULL && strcmp(sp_res->sp_namp, name) == 0);
		sp_res = zed_getspnam(name);
		check("getspnam grows buffer for long line", sp_res != NULL && strcmp(sp_res->sp_namp, name) == 0);
	}

	/* Verifies a normal line after a 64 KiB line fits even in a small 128-byte buffer. */
	error = zed_getpwnam_r("after64k", &pw, small_work, sizeof(small_work), &pw_res);
	check("passwd normal line after 64KiB with small buffer", error == 0 && pw_res != NULL && pw.pw_uid == 2000U);
	error = zed_getgrnam_r("gafter64k", &gr, small_work, sizeof(small_work), &gr_res);
	check("group normal line after 64KiB with small buffer", error == 0 && gr_res != NULL && gr.gr_gid == 4000U);
	error = zed_getspnam_r("safter64k", &sp, small_work, sizeof(small_work), &sp_res);
	check("shadow normal line after 64KiB with small buffer", error == 0 && sp_res != NULL);

	/* Verifies ERANGE on a matching 64 KiB line, then success with a larger buffer. */
	error = zed_getpwnam_r("u65536", &pw, small_work, sizeof(small_work), &pw_res);
	check("getpwnam_r ERANGE on small buffer for 64KiB match", error == ERANGE && pw_res == NULL);
	error = zed_getpwnam_r("u65536", &pw, big_work, 131072U, &pw_res);
	check("getpwnam_r retry with larger buffer succeeds", error == 0 && pw_res != NULL && pw.pw_uid == 1003U);

	error = zed_getgrnam_r("g65536", &gr, small_work, sizeof(small_work), &gr_res);
	check("getgrnam_r ERANGE on small buffer for 64KiB match", error == ERANGE && gr_res == NULL);
	error = zed_getgrnam_r("g65536", &gr, big_work, 131072U, &gr_res);
	check("getgrnam_r retry with larger buffer succeeds", error == 0 && gr_res != NULL && gr.gr_gid == 3003U);

	error = zed_getspnam_r("s65536", &sp, small_work, sizeof(small_work), &sp_res);
	check("getspnam_r ERANGE on small buffer for 64KiB match", error == ERANGE && sp_res == NULL);
	error = zed_getspnam_r("s65536", &sp, big_work, 131072U, &sp_res);
	check("getspnam_r retry with larger buffer succeeds", error == 0 && sp_res != NULL);

	/* Verifies initgroups finds members at the end of a 64 KiB line and after it. */
	recorded_group_count = 0;
	error = zed_initgroups("enduser65536", 10U);
	check("initgroups succeeds on 64KiB group line", error == 0);
	check("initgroups includes 64KiB group gid", recorded_has_gid(3003U));
	check("initgroups includes group after 64KiB", recorded_has_gid(4000U));

	/* Verifies getpwent / getgrent / getspent iterate across 64 KiB lines cleanly. */
	zed_setpwent();
	i = 0;
	while ((pw_res = zed_getpwent()) != NULL)
		i++;
	zed_endpwent();
	check("getpwent reads all 5 entries including 64KiB", i == 5U);

	zed_setgrent();
	i = 0;
	while ((gr_res = zed_getgrent()) != NULL)
		i++;
	zed_endgrent();
	check("getgrent reads all 5 entries including 64KiB", i == 5U);

	zed_setspent();
	i = 0;
	while ((sp_res = zed_getspent()) != NULL)
		i++;
	zed_endspent();
	check("getspent reads all 5 entries including 64KiB", i == 5U);

	/* Verifies passwd/group/shadow non-_r buffers remain separate from one another. */
	pw_res = zed_getpwnam("after64k");
	gr_res = zed_getgrnam("g65536");
	sp_res = zed_getspnam("s65536");
	check("non-_r passwd buffer independent of group and shadow",
	      pw_res != NULL && strcmp(pw_res->pw_name, "after64k") == 0 &&
	      gr_res != NULL && strcmp(gr_res->gr_name, "g65536") == 0 &&
	      sp_res != NULL && strcmp(sp_res->sp_namp, "s65536") == 0);

	free(pw_file);
	free(gr_file);
	free(sp_file);
	free(big_work);
}

/* Tests a final member straddling byte 1023/1024 and final lines without newline. */
static void
test_boundary_member_and_no_newline(
	void)
{
	char *line;
	struct group gr;
	struct group *gr_res;
	struct passwd pw;
	struct passwd *pw_res;
	struct spwd sp;
	struct spwd *sp_res;
	char *work;
	int error;

	work = (char *)malloc(131072U);

	/* Places "longmembername" so it starts before byte 1023 and ends after byte 1024. */
	line = build_group_line(1030U, "wheel", 0U, "longmembername", 0);
	set_group_str(line);

	error = zed_getgrnam_r("wheel", &gr, work, 131072U, &gr_res);
	check("boundary-crossing last member found by getgrnam_r",
	      error == 0 && gr_res != NULL && group_has_member(gr_res, "longmembername"));
	check("truncated prefix of boundary member not present",
	      gr_res != NULL && !group_has_member(gr_res, "longmem"));

	recorded_group_count = 0;
	error = zed_initgroups("longmembername", 100U);
	check("initgroups finds boundary-crossing last member without newline",
	      error == 0 && recorded_has_gid(0U));
	recorded_group_count = 0;
	error = zed_initgroups("longmem", 100U);
	check("initgroups does not match truncated prefix",
	      error == 0 && !recorded_has_gid(0U));
	free(line);

	/* 64 KiB final lines without trailing newline for passwd and shadow. */
	line = build_passwd_line(65536U, "eofpw", 777U, 0);
	set_passwd_str(line);
	error = zed_getpwnam_r("eofpw", &pw, work, 131072U, &pw_res);
	check("64KiB final passwd line without newline found", error == 0 && pw_res != NULL && pw.pw_uid == 777U);
	free(line);

	line = build_shadow_line(65536U, "eofsp", 0);
	set_shadow_str(line);
	error = zed_getspnam_r("eofsp", &sp, work, 131072U, &sp_res);
	check("64KiB final shadow line without newline found", error == 0 && sp_res != NULL);
	free(line);

	free(work);
}

/* Tests embedded NUL handling, strict ID parsing, and ENOMEM propagation. */
static void
test_nul_parse_id_and_enomem(
	void)
{
	static const char nul_pw[] =
		"bad\0good:x:1:1::/home/good:/bin/sh\n"
		"okuser:x:4294967294:0::/home/ok:/bin/sh\n"
		"plusuid:x:+7:0::/home/p:/bin/sh\n"
		"spaceuid:x: 7:0::/home/s:/bin/sh\n"
		"negatuid:x:-1:0::/home/n:/bin/sh\n"
		"maxuid:x:4294967295:0::/home/m:/bin/sh\n"
		"tailnul\0hidden:x:9:9::/home/h:/bin/sh";
	static const char nul_gr[] =
		"bad\0g:x:1:alice\n"
		"plusgid:x:+7:alice\n"
		"spacegid:x: 7:alice\n"
		"maxgid:x:4294967295:alice\n"
		"okgrp:x:4294967294:alice\n";
	struct passwd pw;
	struct passwd *pw_res;
	struct group gr;
	struct group *gr_res;
	char work[1024];
	int error;

	test_passwd_data = nul_pw;
	test_passwd_len = sizeof(nul_pw) - 1U;
	test_group_data = nul_gr;
	test_group_len = sizeof(nul_gr) - 1U;

	/* Embedded NUL lines are discarded completely; subsequent lines are parsed. */
	error = zed_getpwnam_r("bad", &pw, work, sizeof(work), &pw_res);
	check("passwd line with embedded NUL skipped (prefix)", error == 0 && pw_res == NULL);
	error = zed_getpwnam_r("good", &pw, work, sizeof(work), &pw_res);
	check("passwd line with embedded NUL skipped (suffix)", error == 0 && pw_res == NULL);
	error = zed_getpwnam_r("hidden", &pw, work, sizeof(work), &pw_res);
	check("final passwd line with embedded NUL skipped", error == 0 && pw_res == NULL);
	error = zed_getpwnam_r("okuser", &pw, work, sizeof(work), &pw_res);
	check("passwd UINT32_MAX-1 accepted after NUL line",
	      error == 0 && pw_res != NULL && pw.pw_uid == 4294967294U);

	/* Strict parse_id rejects +, -, leading space, and 4294967295. */
	error = zed_getpwnam_r("plusuid", &pw, work, sizeof(work), &pw_res);
	check("parse_id rejects +7 uid", error == 0 && pw_res == NULL);
	error = zed_getpwnam_r("spaceuid", &pw, work, sizeof(work), &pw_res);
	check("parse_id rejects leading-space uid", error == 0 && pw_res == NULL);
	error = zed_getpwnam_r("negatuid", &pw, work, sizeof(work), &pw_res);
	check("parse_id rejects -1 uid", error == 0 && pw_res == NULL);
	error = zed_getpwnam_r("maxuid", &pw, work, sizeof(work), &pw_res);
	check("parse_id rejects 4294967295 uid", error == 0 && pw_res == NULL);

	error = zed_getgrnam_r("plusgid", &gr, work, sizeof(work), &gr_res);
	check("parse_id rejects +7 gid", error == 0 && gr_res == NULL);
	error = zed_getgrnam_r("spacegid", &gr, work, sizeof(work), &gr_res);
	check("parse_id rejects leading-space gid", error == 0 && gr_res == NULL);
	error = zed_getgrnam_r("maxgid", &gr, work, sizeof(work), &gr_res);
	check("parse_id rejects 4294967295 gid", error == 0 && gr_res == NULL);
	error = zed_getgrnam_r("okgrp", &gr, work, sizeof(work), &gr_res);
	check("parse_id accepts 4294967294 gid", error == 0 && gr_res != NULL && gr.gr_gid == 4294967294U);

	/* Allocation failure returns ENOMEM rather than reporting not-found. */
	test_fail_alloc = 1;
	error = zed_getpwnam_r("okuser", &pw, work, sizeof(work), &pw_res);
	check("getpwnam_r reports ENOMEM on alloc failure", error == ENOMEM && pw_res == NULL);

	test_fail_alloc = 1;
	error = zed_getgrnam_r("okgrp", &gr, work, sizeof(work), &gr_res);
	check("getgrnam_r reports ENOMEM on alloc failure", error == ENOMEM && gr_res == NULL);

	test_fail_alloc = 1;
	errno = 0;
	error = zed_initgroups("alice", 10U);
	check("initgroups reports ENOMEM on alloc failure", error == -1 && errno == ENOMEM);

	test_fail_alloc = 0;
}

#if defined(TEST_WITH_THREADS)
static pthread_key_t dtor_test_key;
static int dtor_lookup_ok;

/* Calls getpwnam() inside a pthread_key destructor, then runs __account_thread_exit(). */
static void
key_destructor_calls_getpwnam(
	void *arg)
{
	struct passwd *pw;

	(void)arg;
	pw = zed_getpwnam("u65536");
	if (pw != NULL && pw->pw_uid == 1003U)
		dtor_lookup_ok = 1;
	__account_thread_exit();
}

static void *
worker_key_dtor(
	void *arg)
{
	(void)arg;
	pthread_setspecific(dtor_test_key, (void *)1);
	return NULL;
}

static void *
worker_many_cycles(
	void *arg)
{
	struct passwd *pw;
	struct group *gr;
	struct spwd *sp;

	(void)arg;
	pw = zed_getpwnam("u65536");
	gr = zed_getgrnam("g65536");
	sp = zed_getspnam("s65536");
	if (pw == NULL || gr == NULL || sp == NULL)
		return (void *)1;
	__account_thread_exit();
	return NULL;
}

static void *
worker_other_thread_exit(
	void *arg)
{
	struct passwd *pw;

	(void)arg;
	pw = zed_getpwnam("u65536b");
	if (pw == NULL || pw->pw_uid != 1004U)
		return (void *)1;
	__account_thread_exit();
	return NULL;
}

/* Exercises thread-exit cleanup after key destructors, cross-thread isolation, and many cycles. */
static void
test_thread_exit_cleanup(
	void)
{
	char *pw_line_a;
	char *pw_line_b;
	char *pw_both;
	char *gr_line;
	char *sp_line;
	struct passwd *pw_a;
	pthread_t tid;
	void *ret;
	int i;
	int all_ok;

	pw_line_a = build_passwd_line(65536U, "u65536", 1003U, 1);
	pw_line_b = build_passwd_line(65536U, "u65536b", 1004U, 1);
	pw_both = (char *)malloc(strlen(pw_line_a) + strlen(pw_line_b) + 1U);
	strcpy(pw_both, pw_line_a);
	strcat(pw_both, pw_line_b);
	gr_line = build_group_line(65536U, "g65536", 3003U, "alice", 1);
	sp_line = build_shadow_line(65536U, "s65536", 1);
	set_passwd_str(pw_both);
	set_group_str(gr_line);
	set_shadow_str(sp_line);

	/* Thread A holds a getpwnam result while thread B calls getpwnam and exits. */
	pw_a = zed_getpwnam("u65536");
	check("thread A gets u65536 before thread B runs",
	      pw_a != NULL && pw_a->pw_uid == 1003U && strcmp(pw_a->pw_name, "u65536") == 0);
	pthread_create(&tid, NULL, worker_other_thread_exit, NULL);
	pthread_join(tid, &ret);
	check("thread B lookup and exit succeeds", ret == NULL);
	check("thread A result stays valid after thread B exits",
	      pw_a != NULL && pw_a->pw_uid == 1003U &&
	      strcmp(pw_a->pw_name, "u65536") == 0 &&
	      strcmp(pw_a->pw_shell, "/bin/sh") == 0);

	/* Key destructor calling getpwnam on a 64 KiB line before __account_thread_exit(). */
	dtor_lookup_ok = 0;
	pthread_key_create(&dtor_test_key, key_destructor_calls_getpwnam);
	pthread_create(&tid, NULL, worker_key_dtor, NULL);
	pthread_join(tid, NULL);
	pthread_key_delete(dtor_test_key);
	check("getpwnam inside pthread_key destructor succeeds and frees cleanly", dtor_lookup_ok == 1);

	/* Many thread create/exit cycles allocating 64 KiB buffers: LSan checks 0 leaks. */
	all_ok = 1;
	for (i = 0; i < 32; i++) {
		pthread_create(&tid, NULL, worker_many_cycles, NULL);
		pthread_join(tid, &ret);
		if (ret != NULL)
			all_ok = 0;
	}
	check("32 thread create/exit cycles with 64KiB buffers succeed", all_ok == 1);

	free(pw_line_a);
	free(pw_line_b);
	free(pw_both);
	free(gr_line);
	free(sp_line);
}
#endif

int
main(
	void)
{
	test_long_lines_and_boundaries();
	test_boundary_member_and_no_newline();
	test_nul_parse_id_and_enomem();
#if defined(TEST_WITH_THREADS)
	test_thread_exit_cleanup();
#endif

	/* Releases the main thread's buffers so LSan verifies zero leaks on exit. */
	__account_thread_exit();

	if (test_failures != 0) {
		printf("account-long-line-host-test: FAIL (%d of %d)\n", test_failures, test_checks);
		return 1;
	}
	printf("account-long-line-host-test: PASS (%d checks)\n", test_checks);
	return 0;
}
