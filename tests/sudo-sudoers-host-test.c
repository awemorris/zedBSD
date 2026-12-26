/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of sudo's reading of /etc/sudoers: the grammar and its errors
 * with their lines, the match of a request, the status of the file and its
 * reading, what -l shows, the canonical path, and the parser fed broken
 * bytes.  The names and the paths the match
 * looks up are this file's.  The expected values are worked out from the rules.
 *
 *   sudo-sudoers-host-test WORKDIR
 *
 * Built by tests/sudo-sudoers-host-test.sh.
 */

#include "userland/base/sudo/sudo.h"
#include "userland/base/sudo/sudoers.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define CHECK(condition) check((condition) != 0, __LINE__, #condition)
#define CHECK_TEXT(actual, expected) check_text((actual), (expected), __LINE__)

/* The mutated inputs of the broken-bytes test. */
#define TEST_MUTATIONS	100000

/* The nanoseconds of a second, as timestamp_timeout is kept. */
#define TEST_SECOND	((uint64_t)1000000000U)

/* Whose a file of rules must be. */
uid_t sudo_test_owner;
gid_t sudo_test_group;

static int checks;
static int failures;
static const char *work;
static struct sudoers rules;
static struct sudoers_error parse_error;

/* What the lookups of the match answer, and how often they looked at a path. */
static int test_deploy_path_error;
static int test_path_looks;

static void check(int good, int line, const char *text);
static void check_text(const char *actual, const char *expected, int line);
static int parse(const char *text);
static int parse_bytes(const char *text, size_t length);
static int look_group(const char *name, gid_t *gid);
static int look_user(const char *name, uid_t *uid);
static int look_path(const char *path, char *result, size_t size);
static void write_file(const char *path, const char *text, size_t length, mode_t mode);
static void test_grammar(void);
static void test_errors(void);
static void test_match(void);
static void test_match_runas(void);
static void test_match_errors(void);
static void request_kei(struct sudoers_request *request);
static void test_status(void);
static void test_load(void);
static void test_list(void);
static void test_canonical(void);
static void test_broken_bytes(void);

static const struct sudoers_lookup test_lookup = { look_group, look_user, look_path };

int
main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: sudo-sudoers-host-test WORKDIR\n");
		return 2;
	}
	work = argv[1];
	sudo_test_owner = getuid();
	sudo_test_group = getgid();
	test_grammar();
	test_errors();
	test_match();
	test_match_runas();
	test_match_errors();
	test_status();
	test_load();
	test_list();
	test_canonical();
	test_broken_bytes();
	printf("sudo-sudoers-host-test: %d checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("sudo-sudoers-host-test: FAIL\n");
		return 1;
	}
	printf("sudo-sudoers-host-test: PASS\n");
	return 0;
}

/* Counts a check, and says where it failed. */
static void
check(int good, int line, const char *text)
{
	checks++;
	if (!good) {
		failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

/* Counts a comparison of texts, and shows both when they differ. */
static void
check_text(const char *actual, const char *expected, int line)
{
	checks++;
	if (actual == NULL || strcmp(actual, expected) != 0) {
		failures++;
		printf("FAIL line %d: got '%s', expected '%s'\n", line, actual == NULL ? "(null)" : actual, expected);
	}
}

static int
parse_bytes(const char *text, size_t length)
{
	return sudoers_parse(text, length, "f", &rules, &parse_error);
}

static int
parse(const char *text)
{
	return parse_bytes(text, strlen(text));
}

/* The groups: wheel and adm are one ID; "broken" cannot be read. */
static int
look_group(const char *name, gid_t *gid)
{
	static const struct {
		const char *name;
		gid_t gid;
	} groups[] = { { "root", 0 }, { "wheel", 10 }, { "adm", 10 }, { "video", 44 }, { "ops", 500 }, { "kei", 1000 },
		{ "guest", 1001 }, { "deploy", 1002 } };
	size_t index;

	if (strcmp(name, "broken") == 0)
		return EMFILE;
	for (index = 0; index < sizeof(groups) / sizeof(groups[0]); index++) {
		if (strcmp(groups[index].name, name) == 0) {
			*gid = groups[index].gid;
			return 0;
		}
	}
	return ENOENT;
}

/* The users: toor is another name of root; "broken" cannot be read. */
static int
look_user(const char *name, uid_t *uid)
{
	static const struct {
		const char *name;
		uid_t uid;
	} users[] = { { "root", 0 }, { "toor", 0 }, { "kei", 1000 }, { "guest", 1001 }, { "deploy", 1002 } };
	size_t index;

	if (strcmp(name, "broken") == 0)
		return EIO;
	for (index = 0; index < sizeof(users) / sizeof(users[0]); index++) {
		if (strcmp(users[index].name, name) == 0) {
			*uid = users[index].uid;
			return 0;
		}
	}
	return ENOENT;
}

/* /bin is a link to /usr/bin; the paths of deploy's directory answer as the test says. */
static int
look_path(const char *path, char *result, size_t size)
{
	test_path_looks++;
	if (strncmp(path, "/home/deploy/", 13) == 0 && test_deploy_path_error != 0)
		return test_deploy_path_error;
	if (strncmp(path, "/missing", 8) == 0)
		return ENOENT;
	if (strncmp(path, "/bin/", 5) == 0) {
		(void)snprintf(result, size, "/usr%s", path);
		return 0;
	}
	(void)snprintf(result, size, "%s", path);
	return 0;
}

static void
write_file(const char *path, const char *text, size_t length, mode_t mode)
{
	FILE *file;

	(void)unlink(path);
	file = fopen(path, "w");
	if (file == NULL || fwrite(text, 1U, length, file) != length || fclose(file) != 0 || chmod(path, mode) != 0) {
		fprintf(stderr, "cannot write %s\n", path);
		exit(2);
	}
}

/* Each form of the grammar. */
static void
test_grammar(void)
{
	/*
	 * A minute is 60e9 nanoseconds.  2^64 - 1 of them are 307445734 whole
	 * minutes and 33.709551615 seconds more, 0.561825860250 of a minute.
	 */
	static const struct {
		const char *written;
		uint64_t nanoseconds;
	} timeouts[] = {
		{ "0", 0U },
		{ "-0", 0U },
		{ "0.0", 0U },
		{ "-0.000", 0U },
		{ "2.5", 150U * TEST_SECOND },
		{ ".5", 30U * TEST_SECOND },
		{ "5.", 300U * TEST_SECOND },
		{ "0.0000000001", 6U },
		{ "0.00000000001", 0U },
		{ "60", 3600U * TEST_SECOND },
		{ "1440", 86400U * TEST_SECOND },
		{ "307445734", 307445734U * (60U * TEST_SECOND) },
		{ "307445734.5", 307445734U * (60U * TEST_SECOND) + 30U * TEST_SECOND },
		{ "307445734.6", UINT64_MAX },
		{ "307445735", UINT64_MAX },
		{ "99999999999999999999999999", UINT64_MAX },
		{ "-1", UINT64_MAX },
		{ "-0.5", UINT64_MAX }
	};
	const struct sudoers_spec *spec;
	char text[128];
	size_t index;

	/* Empty files, comments, and no end of line at the last line. */
	CHECK(parse("") == 0 && rules.spec_count == 0U && rules.timeout == 300U * TEST_SECOND && !rules.secure_path_set);
	CHECK(parse("\n\n  # a comment\n# 1000 is a comment\n#includes are only words\nkei ALL=ALL") == 0);
	CHECK(rules.spec_count == 1U);
	CHECK(parse("kei ALL=ALL # #include does nothing here\n") == 0 && rules.spec_count == 1U);

	/* A comment does not continue, so it never swallows the line below. */
	CHECK(parse("# note \\\nkei ALL=ALL\n") == 0 && rules.spec_count == 1U);
	CHECK(parse("kei ALL=ALL # note \\\nkei ALL=!ALL\n") == 0 && rules.spec_count == 2U);

	/* Continued lines join, and blanks around the punctuation are free. */
	CHECK(parse("kei\\\n ALL = (  ALL : wheel ) \\\n  NOPASSWD : ALL , !/bin/sh\n") == 0);
	CHECK(rules.spec_count == 2U);
	spec = &rules.specs[0];
	CHECK(spec->runas_written && spec->no_password && spec->all && !spec->negated);
	CHECK(spec->runas_users.count == 1U && spec->runas_groups.count == 1U);
	spec = &rules.specs[1];
	CHECK(spec->runas_written && spec->no_password && !spec->all && spec->negated);
	CHECK_TEXT(rules.text + spec->path, "/bin/sh");
	CHECK(spec->arguments == SUDOERS_ARGUMENTS_ANY);

	/* The tags carry over until changed; a command without a tag before has none. */
	CHECK(parse("kei ALL=/a, NOPASSWD: /b, /c, PASSWD: /d\n") == 0);
	CHECK(!rules.specs[0].no_password && rules.specs[1].no_password && rules.specs[2].no_password &&
	    !rules.specs[3].no_password);

	/* "" means no arguments, words mean exactly these; escapes are taken off. */
	CHECK(parse("kei ALL=/bin/id \"\", /bin/echo a\\,b c\\:d e\\=f g\\\\h i\\ j k\\#l (x) ! m\n") == 0);
	CHECK(rules.specs[0].arguments == SUDOERS_ARGUMENTS_NONE);
	CHECK(rules.specs[1].arguments == SUDOERS_ARGUMENTS_LIST && rules.specs[1].words.count == 9U);
	CHECK_TEXT(rules.text + rules.words[rules.specs[1].words.first], "a,b");
	CHECK_TEXT(rules.text + rules.words[rules.specs[1].words.first + 1], "c:d");
	CHECK_TEXT(rules.text + rules.words[rules.specs[1].words.first + 2], "e=f");
	CHECK_TEXT(rules.text + rules.words[rules.specs[1].words.first + 3], "g\\h");
	CHECK_TEXT(rules.text + rules.words[rules.specs[1].words.first + 4], "i j");
	CHECK_TEXT(rules.text + rules.words[rules.specs[1].words.first + 5], "k#l");
	CHECK_TEXT(rules.text + rules.words[rules.specs[1].words.first + 6], "(x)");
	CHECK_TEXT(rules.text + rules.words[rules.specs[1].words.first + 7], "!");
	CHECK_TEXT(rules.text + rules.words[rules.specs[1].words.first + 8], "m");

	/* Names with escapes, lists, negations and groups. */
	CHECK(parse("we\\!rd, !bob, !!%wheel, ALL ALL=ALL\n") == 0);
	CHECK(rules.item_count == 4U);
	CHECK_TEXT(rules.text + rules.items[0].name, "we!rd");
	CHECK(rules.items[1].negated && !rules.items[2].negated && rules.items[2].kind == SUDOERS_ITEM_GROUP);
	CHECK(rules.items[3].kind == SUDOERS_ITEM_ALL);

	/* The forms of the run-as list. */
	CHECK(parse("a ALL=() ALL\nb ALL=(:video) ALL\nc ALL=(x, y) ALL\nd ALL=(x : y, z) ALL\ne ALL=/q\n") == 0);
	CHECK(rules.specs[0].runas_written && rules.specs[0].runas_users.count == 0U && rules.specs[0].runas_groups.count == 0U);
	CHECK(rules.specs[1].runas_users.count == 0U && rules.specs[1].runas_groups.count == 1U);
	CHECK(rules.specs[2].runas_users.count == 2U && rules.specs[2].runas_groups.count == 0U);
	CHECK(rules.specs[3].runas_users.count == 1U && rules.specs[3].runas_groups.count == 2U);
	CHECK(!rules.specs[4].runas_written);

	/* The settings; a later value of one replaces an earlier one. */
	CHECK(parse("Defaults env_reset, tty_tickets\n") == 0 && rules.timeout == 300U * TEST_SECOND);
	CHECK(parse("Defaults timestamp_timeout=1\nDefaults timestamp_timeout=\"7\"\n") == 0 &&
	    rules.timeout == 420U * TEST_SECOND);
	for (index = 0; index < sizeof(timeouts) / sizeof(timeouts[0]); index++) {
		(void)snprintf(text, sizeof(text), "Defaults timestamp_timeout=%s\n", timeouts[index].written);
		CHECK(parse(text) == 0 && rules.timeout == timeouts[index].nanoseconds);
		if (rules.timeout != timeouts[index].nanoseconds)
			printf("  %s gives %llu\n", timeouts[index].written, (unsigned long long)rules.timeout);
	}
	/* The switches, and the "!" before them; !timestamp_timeout is a time of 0. */
	CHECK(parse("kei ALL=ALL\n") == 0 && rules.tty_tickets == 1 && rules.authenticate == 1);
	CHECK(parse("Defaults !tty_tickets, !authenticate\n") == 0 && rules.tty_tickets == 0 && rules.authenticate == 0);
	CHECK(parse("Defaults !tty_tickets\nDefaults tty_tickets\n") == 0 && rules.tty_tickets == 1);
	CHECK(parse("Defaults !!authenticate\n") == 0 && rules.authenticate == 1);
	CHECK(parse("Defaults !timestamp_timeout\n") == 0 && rules.timeout == 0U);
	CHECK(parse("Defaults !timestamp_timeout\nDefaults timestamp_timeout=2\n") == 0 &&
	    rules.timeout == 120U * TEST_SECOND);

	/* !authenticate is NOPASSWD: for a command without a tag, wherever it stands; a tag wins over it. */
	CHECK(parse("kei ALL=/a, PASSWD: /b, /c, NOPASSWD: /d\nguest ALL=/e\nDefaults !authenticate\n") == 0);
	CHECK(rules.specs[0].no_password && !rules.specs[1].no_password && !rules.specs[2].no_password &&
	    rules.specs[3].no_password && rules.specs[4].no_password);
	CHECK(parse("Defaults !authenticate\nDefaults authenticate\nkei ALL=/a, NOPASSWD: /b\n") == 0);
	CHECK(!rules.specs[0].no_password && rules.specs[1].no_password);

	CHECK(parse("Defaults secure_path=\"/a:/b/c.d\" # x\n") == 0 && rules.secure_path_set);
	CHECK_TEXT(rules.text + rules.secure_path, "/a:/b/c.d");
	CHECK(parse("Defaults secure_path=/opt/bin\n") == 0);
	CHECK_TEXT(rules.text + rules.secure_path, "/opt/bin");

	/* ":" needs no quotes in a value of Defaults; "," still ends it. */
	CHECK(parse("Defaults secure_path=/sbin:/bin, timestamp_timeout=1 # x\n") == 0 &&
	    rules.timeout == 60U * TEST_SECOND);
	CHECK_TEXT(rules.text + rules.secure_path, "/sbin:/bin");
	CHECK(parse("Defaults secure_path=\"/a#b\"\n") == 0);
	CHECK_TEXT(rules.text + rules.secure_path, "/a#b");

	/* A user named Defaultsx is a user. */
	CHECK(parse("Defaultsx ALL=ALL\n") == 0 && rules.spec_count == 1U);
}

/* Every refusal, with its line and reason. */
static void
test_errors(void)
{
	static const struct {
		const char *text;
		const char *reason;
	} errors[] = {
		{ "@include /etc/x", "include files are not supported" },
		{ "@includedir /etc/sudoers.d", "include files are not supported" },
		{ "#include /etc/x", "include files are not supported" },
		{ "  #includedir /etc/sudoers.d", "include files are not supported" },
		{ "#1000 ALL=ALL", "numeric IDs are not supported; put a space after # for a comment" },
		{ "%#10 ALL=ALL", "numeric IDs are not supported; put a space after # for a comment" },
		{ "kei ALL=(#0) ALL", "numeric IDs are not supported; put a space after # for a comment" },
		{ "kei web1=ALL", "the host must be ALL; host names are not supported" },
		{ "kei 10.0.0.1=ALL", "the host must be ALL; host names are not supported" },
		{ "kei !ALL=ALL", "the host must be ALL; host names are not supported" },
		{ "kei ALL,web=ALL", "the host must be ALL; host names are not supported" },
		{ "kei ALL=ALL : web=ALL", "only one host part is supported" },
		{ "Defaults env_keep+=\"X\"", "env_keep is not supported" },
		{ "Defaults env_check=X", "env_check is not supported" },
		{ "Defaults !env_delete", "env_delete is not supported" },
		{ "Defaults lecture=never", "the Defaults setting lecture is not supported" },
		{ "Defaults !lecture", "the Defaults setting lecture is not supported" },
		{ "Defaults:kei env_reset", "Defaults for a user, host or command are not supported" },
		{ "Defaults@host env_reset", "Defaults for a user, host or command are not supported" },
		{ "Defaults>root env_reset", "Defaults for a user, host or command are not supported" },
		{ "Defaults!/bin/sh env_reset", "Defaults for a user, host or command are not supported" },
		{ "User_Alias A = kei", "aliases are not supported" },
		{ "Runas_Alias A = root", "aliases are not supported" },
		{ "Host_Alias A = h", "aliases are not supported" },
		{ "Cmnd_Alias A = /bin/sh", "aliases are not supported" },
		{ "Cmd_Alias A = /bin/sh", "aliases are not supported" },
		{ "kei ALL=/bin/ls *", "wildcards and regular expressions are not supported" },
		{ "kei ALL=/bin/l?", "wildcards and regular expressions are not supported" },
		{ "kei ALL=/bin/x [a]", "wildcards and regular expressions are not supported" },
		{ "kei ALL=/bin/x ^a$", "wildcards and regular expressions are not supported" },
		{ "kei ALL=^/bin/x", "wildcards and regular expressions are not supported" },
		{ "kei ALL=/usr/sbin/", "a directory is not supported as a command" },
		{ "kei ALL=NOEXEC: /bin/x", "the tag NOEXEC is not supported" },
		{ "kei ALL=SETENV: ALL", "the tag SETENV is not supported" },
		{ "kei ALL=sudoedit /etc/x", "sudoedit is not supported" },
		{ "kei ALL=list", "list is not supported" },
		{ "kei ALL=sha256:abc /bin/x", "sha256 is not supported" },
		{ "+admins ALL=ALL", "+admins is not supported" },
		{ "kei ALL=+x", "+x is not supported" },
		{ "kei", "expected a host (ALL) before '='" },
		{ "kei=ALL", "expected a host (ALL) before '='" },
		{ "kei, ALL=ALL", "expected a host (ALL) before '='" },
		{ "kei ALL", "expected '=' after the host ALL" },
		{ "kei ALL=", "expected a command: ALL or an absolute path" },
		{ "kei ALL=reboot", "expected a command: ALL or an absolute path" },
		{ "kei ALL=ALL x", "expected ',' or the end of the line after ALL" },
		{ "kei ALL=(root ALL", "expected ')' after the run-as list" },
		{ "kei ALL=(:%x) ALL", "expected a group name without %" },
		{ "! ALL=ALL", "expected a host (ALL) before '='" },
		{ "kei ALL=/bin/x a=b", "expected \\= for '=' in a command" },
		{ "kei ALL=/bin/x a:b", "expected \\: for ':' in a command" },
		{ "kei ALL=/bin/x \\!", "expected , : = \\, a space or # after a backslash" },
		{ "kei ALL=/bin/x \"\" a", "expected nothing after \"\"" },
		{ "kei ALL=/bin/x a \"\"", "expected \"\" alone" },
		{ "Defaults timestamp_timeout=5x", "expected a number of minutes for timestamp_timeout" },
		{ "Defaults timestamp_timeout=1.2.3", "expected a number of minutes for timestamp_timeout" },
		{ "Defaults timestamp_timeout=1e3", "expected a number of minutes for timestamp_timeout" },
		{ "Defaults timestamp_timeout=-", "expected a number of minutes for timestamp_timeout" },
		{ "Defaults timestamp_timeout=.", "expected a number of minutes for timestamp_timeout" },
		{ "Defaults timestamp_timeout=\"\"", "expected a number of minutes for timestamp_timeout" },
		{ "Defaults timestamp_timeout=", "expected a number of minutes for timestamp_timeout" },
		{ "Defaults timestamp_timeout", "expected '=' after timestamp_timeout" },
		{ "Defaults !timestamp_timeout=1", "expected no value for !timestamp_timeout" },
		{ "Defaults !secure_path", "!secure_path is not supported" },
		{ "Defaults !env_reset", "!env_reset is not supported" },
		{ "Defaults !!!env_reset", "!env_reset is not supported" },
		{ "Defaults tty_tickets=1", "expected no value for tty_tickets" },
		{ "Defaults !authenticate=1", "expected no value for authenticate" },
		{ "Defaults !lecture", "the Defaults setting lecture is not supported" },
		{ "Defaults env_reset=1", "expected no value for env_reset" },
		{ "Defaults env_reset x", "expected ',' or the end of the line" },
		{ "Defaults", "expected a Defaults setting" },
		{ "Defaults secure_path=bin", "expected absolute directories separated by ':' in secure_path" },
		{ "Defaults secure_path=\"/a:/b/..\"", "expected absolute directories separated by ':' in secure_path" },
		{ "Defaults secure_path=\"/a:./b\"", "expected absolute directories separated by ':' in secure_path" },
		{ "Defaults secure_path=\"/a:\"", "expected absolute directories separated by ':' in secure_path" },
		{ "Defaults secure_path=\"/a::/b\"", "expected absolute directories separated by ':' in secure_path" },
		{ "Defaults secure_path=/a=b", "expected quotes around the value of secure_path" },
		{ "Defaults secure_path=/a:b", "expected absolute directories separated by ':' in secure_path" },
		{ "Defaults secure_path=\"/a", "expected '\"' at the end of the string" },
		{ "kei ALL=ALL\r", "expected a line without a carriage return" },
	};
	static const char nul[] = "kei\0 ALL=ALL\n";
	static char many[64U * 1024U];
	size_t used;
	size_t index;
	char text[512];

	/* Each one, alone and after a good line: the line it names is its own. */
	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		CHECK(parse(errors[index].text) == EINVAL);
		CHECK_TEXT(parse_error.reason, errors[index].reason);
		CHECK(parse_error.line == 1UL);
		(void)snprintf(text, sizeof(text), "# first\nroot ALL=ALL\n%s\n", errors[index].text);
		CHECK(parse(text) == EINVAL && parse_error.line == 3UL);
		if (failures != 0)
			break;
	}

	/* A NUL byte, on its line. */
	CHECK(parse_bytes(nul, sizeof(nul) - 1U) == EINVAL);
	CHECK_TEXT(parse_error.reason, "the file holds a NUL byte");
	CHECK(parse_error.line == 1UL);

	/* A continued line's error names where it starts. */
	CHECK(parse("root ALL=ALL\nkei ALL=ALL, \\\n  \\\n  reboot\n") == EINVAL && parse_error.line == 2UL);

	/* A name too long is not shown in part. */
	CHECK(parse("Defaults aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n") == EINVAL);
	CHECK_TEXT(parse_error.reason, "the Defaults setting (a name too long to show) is not supported");

	/* More commands than the rules hold. */
	used = 0;
	used += (size_t)snprintf(many, sizeof(many), "kei ALL=/a");
	for (index = 0; index < SUDOERS_SPECS_MAX; index++)
		used += (size_t)snprintf(many + used, sizeof(many) - used, ",/a");
	CHECK(parse(many) == EINVAL);
	CHECK_TEXT(parse_error.reason, "the file has too many commands");
	used = strlen(many);
	many[used - 3U] = '\0';
	CHECK(parse(many) == 0 && rules.spec_count == SUDOERS_SPECS_MAX);
}

/* The groups of the callers and targets of the matches. */
static gid_t caller_groups[] = { 1000, 10 };
static gid_t root_groups[] = { 0 };
static gid_t guest_groups[] = { 1001 };
static gid_t kei_groups[] = { 1000, 10 };
static gid_t deploy_groups[] = { 1002 };
static char *no_arguments[] = { NULL };
static struct sudoers_answer answer;

/* The request of kei (in wheel) for "/usr/bin/true" as root. */
static void
request_kei(struct sudoers_request *request)
{
	memset(request, 0, sizeof(*request));
	request->user = "kei";
	request->uid = 1000;
	request->groups = caller_groups;
	request->group_count = 2;
	request->target = "root";
	request->target_uid = 0;
	request->target_group = 0;
	request->target_groups = root_groups;
	request->target_group_count = 1;
	request->path = "/usr/bin/true";
	request->arguments = no_arguments;
}

/* The same request run as another target: the user alone, with its own groups. */
static void
request_as(struct sudoers_request *request, const char *target, uid_t uid, gid_t *groups, size_t count)
{
	request_kei(request);
	request->target = target;
	request->target_uid = uid;
	request->target_group = groups[0];
	request->target_groups = groups;
	request->target_group_count = count;
}

/* -g on a request. */
static void
with_group(struct sudoers_request *request, gid_t gid)
{
	request->group_given = 1;
	request->target_group = gid;
}

/* The rules of text asked about a request; returns the match's answer or 0 allowed, and keeps the answer. */
static int
ask(const char *text, const struct sudoers_request *request)
{
	int error;

	error = parse(text);
	if (error != 0) {
		printf("FAIL parse '%s': %s\n", text, parse_error.reason);
		failures++;
		return -1;
	}
	error = sudoers_match(&rules, request, &test_lookup, &answer);
	return error;
}

/* Whether the rules of text permit a request. */
static int
permits(const char *text, const struct sudoers_request *request)
{
	int error;

	error = ask(text, request);
	if (error != 0)
		return -error;
	return answer.allowed;
}

/* The last match wins, the lists, the groups, the commands and the fields of the answer. */
static void
test_match(void)
{
	struct sudoers_request request;
	static char *two[] = { "a", "b", NULL };
	static char *one[] = { "a", NULL };
	static char *three[] = { "a", "b", "c", NULL };
	static char *longer[] = { "a", "bx", NULL };

	request_kei(&request);
	CHECK(permits("kei ALL=ALL", &request) == 1);
	CHECK(answer.listed && answer.all_commands && !answer.no_password && answer.any_all_commands &&
	    !answer.any_no_password && !answer.every_no_password);

	/* The last spec that matches wins. */
	CHECK(permits("kei ALL=ALL, !/usr/bin/true", &request) == 0);
	CHECK(!answer.all_commands);
	CHECK(permits("kei ALL=!/usr/bin/true, ALL", &request) == 1);
	CHECK(permits("kei ALL=ALL\nkei ALL=!ALL\n", &request) == 0);
	CHECK(permits("kei ALL=!ALL\nkei ALL=ALL\n", &request) == 1);
	CHECK(permits("kei ALL=/usr/bin/id", &request) == 0 && answer.listed && !answer.any_all_commands);

	/* In a list the last name that matches wins; an odd number of "!" refuses; "!x" alone names no one. */
	CHECK(permits("!kei ALL=ALL", &request) == 0 && !answer.listed);
	CHECK(permits("ALL, !kei ALL=ALL", &request) == 0 && !answer.listed);
	CHECK(permits("!kei, ALL ALL=ALL", &request) == 1);
	CHECK(permits("!!kei ALL=ALL", &request) == 1);
	CHECK(permits("!guest ALL=ALL", &request) == 0 && !answer.listed);
	CHECK(permits("guest, deploy ALL=ALL", &request) == 0 && !answer.listed);

	/* Groups by their IDs: wheel, another name of it, and the ones that are not there. */
	CHECK(permits("%wheel ALL=ALL", &request) == 1);
	CHECK(permits("%adm ALL=ALL", &request) == 1);
	CHECK(permits("%ops ALL=ALL", &request) == 0);
	CHECK(permits("%nosuch, nosuch ALL=ALL", &request) == 0 && !answer.listed);
	CHECK(permits("ALL, !%wheel ALL=ALL", &request) == 0);
	CHECK(permits("toor ALL=ALL", &request) == 0);
	request.uid = 0;
	request.user = "root";
	CHECK(permits("toor ALL=ALL", &request) == 1);
	request_kei(&request);

	/* A rule's path through a link of a directory is the command's; a link's own name is not. */
	CHECK(permits("kei ALL=/bin/true", &request) == 1);
	CHECK(permits("kei ALL=/missing/true", &request) == 0);
	request.path = "/usr/bin/link-to-true";
	CHECK(permits("kei ALL=/usr/bin/true", &request) == 0);
	request_kei(&request);

	/* Arguments: none written allows any, "" none, words exactly those. */
	request.arguments = two;
	CHECK(permits("kei ALL=/usr/bin/true", &request) == 1);
	CHECK(permits("kei ALL=/usr/bin/true \"\"", &request) == 0);
	CHECK(permits("kei ALL=/usr/bin/true a b", &request) == 1);
	request.arguments = one;
	CHECK(permits("kei ALL=/usr/bin/true a b", &request) == 0);
	request.arguments = three;
	CHECK(permits("kei ALL=/usr/bin/true a b", &request) == 0);
	request.arguments = longer;
	CHECK(permits("kei ALL=/usr/bin/true a b", &request) == 0);
	request.arguments = no_arguments;
	CHECK(permits("kei ALL=/usr/bin/true \"\"", &request) == 1);
	CHECK(permits("kei ALL=/usr/bin/true a b", &request) == 0);
	request.arguments = NULL;
	CHECK(permits("kei ALL=/usr/bin/true \"\"", &request) == 1);
	request_kei(&request);

	/* The fields: NOPASSWD in none, some and all of the specs, and a "!" spec counts for none. */
	CHECK(permits("kei ALL=NOPASSWD: ALL, PASSWD: /usr/bin/true", &request) == 1);
	CHECK(!answer.no_password && answer.any_no_password && !answer.every_no_password);
	CHECK(permits("kei ALL=NOPASSWD: /usr/bin/true, /usr/bin/id", &request) == 1);
	CHECK(answer.no_password && answer.any_no_password && answer.every_no_password);
	CHECK(permits("kei ALL=!/usr/bin/true", &request) == 0 && !answer.listed && !answer.any_all_commands &&
	    !answer.any_no_password && !answer.every_no_password);
	CHECK(permits("kei ALL=NOPASSWD: ALL\nkei ALL=!/usr/bin/true", &request) == 0 && !answer.no_password &&
	    answer.every_no_password);
	CHECK(permits("guest ALL=NOPASSWD: ALL", &request) == 0 && !answer.any_no_password && !answer.every_no_password);

	/* Without a command only the user column counts, and no path is looked at. */
	request.path = NULL;
	test_path_looks = 0;
	CHECK(permits("kei ALL=NOPASSWD: ALL, /usr/bin/true", &request) == 0 && answer.listed && !answer.all_commands &&
	    !answer.no_password && answer.any_all_commands && answer.every_no_password);
	CHECK(test_path_looks == 0);
}

/* The five forms of the run-as list, the tags and lists carrying over, and -g. */
static void
test_match_runas(void)
{
	struct sudoers_request request;

	/* No list: root, and only a group root has. */
	request_kei(&request);
	CHECK(permits("kei ALL=/usr/bin/true", &request) == 1);
	with_group(&request, 44);
	CHECK(permits("kei ALL=/usr/bin/true", &request) == 0);
	with_group(&request, 0);
	CHECK(permits("kei ALL=/usr/bin/true", &request) == 1);
	request_as(&request, "guest", 1001, guest_groups, 1);
	CHECK(permits("kei ALL=/usr/bin/true", &request) == 0);

	/* (users): the user, and a group the target has. */
	CHECK(permits("kei ALL=(guest) /usr/bin/true", &request) == 1);
	with_group(&request, 1001);
	CHECK(permits("kei ALL=(guest) /usr/bin/true", &request) == 1);
	with_group(&request, 44);
	CHECK(permits("kei ALL=(guest) /usr/bin/true", &request) == 0);
	request_kei(&request);
	CHECK(permits("kei ALL=(guest) /usr/bin/true", &request) == 0);

	/* (users : groups): the users, and the groups or a group of the target. */
	with_group(&request, 44);
	CHECK(permits("kei ALL=(root : video) /usr/bin/true", &request) == 1);
	CHECK(permits("kei ALL=(ALL : ALL) /usr/bin/true", &request) == 1);
	with_group(&request, 500);
	CHECK(permits("kei ALL=(root : video) /usr/bin/true", &request) == 0);
	with_group(&request, 0);
	CHECK(permits("kei ALL=(root : video) /usr/bin/true", &request) == 1);
	with_group(&request, 44);
	CHECK(permits("kei ALL=(root : ALL, !video) /usr/bin/true", &request) == 0);
	request_as(&request, "guest", 1001, guest_groups, 1);
	with_group(&request, 1001);
	CHECK(permits("kei ALL=(root : video) /usr/bin/true", &request) == 0);
	CHECK(permits("kei ALL=(guest : video) /usr/bin/true", &request) == 1);

	/* (:groups): the caller alone, with a group of the list. */
	request_as(&request, "kei", 1000, kei_groups, 2);
	with_group(&request, 44);
	CHECK(permits("kei ALL=(:video) /usr/bin/true", &request) == 1);
	with_group(&request, 500);
	CHECK(permits("kei ALL=(:video) /usr/bin/true", &request) == 0);
	request_kei(&request);
	with_group(&request, 44);
	CHECK(permits("kei ALL=(:video) /usr/bin/true", &request) == 0);
	request_kei(&request);
	CHECK(permits("kei ALL=(:video) /usr/bin/true", &request) == 0);

	/* (): the caller alone. */
	CHECK(permits("kei ALL=() /usr/bin/true", &request) == 0);
	request_as(&request, "kei", 1000, kei_groups, 2);
	CHECK(permits("kei ALL=() /usr/bin/true", &request) == 1);
	with_group(&request, 44);
	CHECK(permits("kei ALL=() /usr/bin/true", &request) == 0);
	with_group(&request, 10);
	CHECK(permits("kei ALL=() /usr/bin/true", &request) == 1);

	/* -g alone keeps the caller, who must be one of the users. */
	CHECK(permits("kei ALL=(root : video) /usr/bin/true", &request) == 0);
	CHECK(permits("kei ALL=(kei) /usr/bin/true", &request) == 1);

	/* Groups and negations in the users of a run-as list, the last one winning. */
	request_as(&request, "kei", 1000, kei_groups, 2);
	CHECK(permits("kei ALL=(%wheel) /usr/bin/true", &request) == 1);
	CHECK(permits("kei ALL=(ALL, !kei) /usr/bin/true", &request) == 0);
	CHECK(permits("kei ALL=(!kei, ALL) /usr/bin/true", &request) == 1);
	request_as(&request, "guest", 1001, guest_groups, 1);
	CHECK(permits("kei ALL=(%wheel) /usr/bin/true", &request) == 0);
	CHECK(permits("kei ALL=(toor) /usr/bin/true", &request) == 0);
	request_kei(&request);
	CHECK(permits("kei ALL=(toor) /usr/bin/true", &request) == 1);

	/* A list carries over to the next spec until changed. */
	request_as(&request, "guest", 1001, guest_groups, 1);
	CHECK(permits("kei ALL=(guest) /usr/bin/id, /usr/bin/true", &request) == 1);
	CHECK(permits("kei ALL=(guest) /usr/bin/id, (root) /usr/bin/true", &request) == 0);
	request_kei(&request);
	CHECK(permits("kei ALL=(guest) /usr/bin/id, /usr/bin/true", &request) == 0);

	/* The tag carries over the same way. */
	CHECK(permits("kei ALL=NOPASSWD: /usr/bin/id, /usr/bin/true", &request) == 1 && answer.no_password);
	CHECK(permits("kei ALL=NOPASSWD: /usr/bin/id, PASSWD: /usr/bin/true", &request) == 1 && !answer.no_password);
}

/* A look that fails stops the match; another's broken path does not. */
static void
test_match_errors(void)
{
	static const char *const others = "deploy ALL=(ALL) NOPASSWD: /home/deploy/bin/restart\n%wheel ALL=(ALL) ALL\n";
	struct sudoers_request request;
	struct sudoers_request deploy;
	static const int path_errors[] = { ENOENT, ENOMEM };
	size_t index;

	/* A name that cannot be read, whether it would let or refuse. */
	request_kei(&request);
	CHECK(permits("kei ALL=ALL\n%broken ALL=!ALL\n", &request) == -EMFILE);
	CHECK(permits("broken ALL=!ALL\nkei ALL=ALL\n", &request) == -EIO);
	CHECK(permits("kei ALL=(broken) ALL", &request) == -EIO);
	CHECK(permits("kei ALL=(%broken) ALL", &request) == -EMFILE);
	with_group(&request, 44);
	CHECK(permits("kei ALL=(root : broken) ALL", &request) == -EMFILE);
	request_kei(&request);
	CHECK(permits("kei ALL=(broken : video) ALL", &request) == -EIO);
	test_deploy_path_error = ENOMEM;
	CHECK(permits("kei ALL=/home/deploy/bin/restart", &request) == -ENOMEM);

	/* The path of a rule that is not the caller's is not looked at, whatever it answers. */
	for (index = 0; index < sizeof(path_errors) / sizeof(path_errors[0]); index++) {
		test_deploy_path_error = path_errors[index];
		test_path_looks = 0;
		CHECK(permits(others, &request) == 1 && test_path_looks == 0);
	}

	/* The caller it is of is refused, or the failure is told. */
	request_kei(&deploy);
	deploy.user = "deploy";
	deploy.uid = 1002;
	deploy.groups = deploy_groups;
	deploy.group_count = 1;
	deploy.path = "/home/deploy/bin/restart";
	test_deploy_path_error = ENOENT;
	CHECK(permits(others, &deploy) == 0 && answer.listed);
	test_deploy_path_error = ENOMEM;
	CHECK(permits(others, &deploy) == -ENOMEM);

	/* A refusing spec whose path is not there does not take the permission away. */
	test_deploy_path_error = ENOENT;
	CHECK(permits("%wheel ALL=(ALL) ALL, !/home/deploy/bin/x\n", &request) == 1);
	test_deploy_path_error = 0;
}

/* The status of an open file, or of the open that failed. */
static void
test_status(void)
{
	static const struct {
		int open_error;
		mode_t mode;
		int other_owner;
		int other_group;
		off_t size;
		int result;
	} cases[] = {
		{ ENOENT, 0, 0, 0, 0, SUDOERS_ABSENT },
		{ ELOOP, 0, 0, 0, 0, SUDOERS_BROKEN },
		{ EMFILE, 0, 0, 0, 0, SUDOERS_UNREADABLE },
		{ ENFILE, 0, 0, 0, 0, SUDOERS_UNREADABLE },
		{ ENOMEM, 0, 0, 0, 0, SUDOERS_UNREADABLE },
		{ EIO, 0, 0, 0, 0, SUDOERS_UNREADABLE },
		{ EACCES, 0, 0, 0, 0, SUDOERS_UNREADABLE },
		{ ENOTDIR, 0, 0, 0, 0, SUDOERS_UNREADABLE },
		{ 0, S_IFREG | 0644, 0, 0, 10, SUDOERS_GOOD },
		{ 0, S_IFREG | 0440, 0, 0, 10, SUDOERS_GOOD },
		{ 0, S_IFREG | 0664, 0, 0, 10, SUDOERS_GOOD },
		{ 0, S_IFREG | 0664, 0, 1, 10, SUDOERS_BROKEN },
		{ 0, S_IFREG | 0660, 0, 0, 10, SUDOERS_GOOD },
		{ 0, S_IFREG | 0640, 0, 1, 10, SUDOERS_GOOD },
		{ 0, S_IFREG | 0646, 0, 0, 10, SUDOERS_BROKEN },
		{ 0, S_IFREG | 0442, 0, 0, 10, SUDOERS_BROKEN },
		{ 0, S_IFREG | 0440, 1, 0, 10, SUDOERS_BROKEN },
		{ 0, S_IFIFO | 0440, 0, 0, 0, SUDOERS_BROKEN },
		{ 0, S_IFDIR | 0755, 0, 0, 0, SUDOERS_BROKEN },
		{ 0, S_IFREG | 0440, 0, 0, 65536, SUDOERS_GOOD },
		{ 0, S_IFREG | 0440, 0, 0, 65537, SUDOERS_BROKEN }
	};
	struct sudoers_error error;
	struct stat status;
	size_t index;
	int result;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		memset(&status, 0, sizeof(status));
		status.st_mode = cases[index].mode;
		status.st_uid = sudo_test_owner + (uid_t)cases[index].other_owner;
		status.st_gid = sudo_test_group + (gid_t)cases[index].other_group;
		status.st_size = cases[index].size;
		error.name = "f";
		result = sudoers_status(cases[index].open_error,
		    cases[index].open_error == 0 ? &status : NULL, &error);
		CHECK(result == cases[index].result);
		if (result != cases[index].result)
			printf("  case %zu\n", index);
		CHECK(error.line == 0UL);
		if (result == SUDOERS_BROKEN || result == SUDOERS_UNREADABLE)
			CHECK(error.reason[0] != '\0');
	}
}

/* Real files. */
static void
test_load(void)
{
	struct sudoers_error error;
	struct rlimit limit;
	struct rlimit few;
	char path[4096];
	char link[4096];
	char through[8192];
	char long_name[300];
	int result;
	char *big;
	const char *good = "root ALL=ALL\n%wheel ALL=ALL\n";
	const char *wrong = "root ALL=ALL\nkei ALL=reboot\n";

	(void)snprintf(path, sizeof(path), "%s/load", work);
	write_file(path, good, strlen(good), 0440);
	CHECK(sudoers_load(path, &rules, &error) == SUDOERS_GOOD && rules.spec_count == 2U);
	write_file(path, wrong, strlen(wrong), 0644);
	CHECK(sudoers_load(path, &rules, &error) == SUDOERS_BROKEN && error.line == 2UL);
	CHECK_TEXT(error.name, path);
	write_file(path, good, strlen(good), 0666);
	CHECK(sudoers_load(path, &rules, &error) == SUDOERS_BROKEN);
	CHECK_TEXT(error.reason, "everyone may write it");

	/* The group may write it only when it is root's (here the test's). */
	write_file(path, good, strlen(good), 0660);
	CHECK(sudoers_load(path, &rules, &error) == SUDOERS_GOOD);
	sudo_test_group++;
	CHECK(sudoers_load(path, &rules, &error) == SUDOERS_BROKEN);
	CHECK_TEXT(error.reason, "a group other than root's may write it");
	write_file(path, good, strlen(good), 0640);
	CHECK(sudoers_load(path, &rules, &error) == SUDOERS_GOOD);
	sudo_test_group--;

	/* A link is followed to the file it names, which is checked. */
	write_file(path, good, strlen(good), 0440);
	(void)snprintf(link, sizeof(link), "%s/load-link", work);
	(void)unlink(link);
	CHECK(symlink(path, link) == 0);
	CHECK(sudoers_load(link, &rules, &error) == SUDOERS_GOOD && rules.spec_count == 2U);
	write_file(path, good, strlen(good), 0666);
	CHECK(sudoers_load(link, &rules, &error) == SUDOERS_BROKEN);
	CHECK_TEXT(error.reason, "everyone may write it");

	/* A link to nothing is wrong, not no file; so is one that leads round. */
	CHECK(unlink(path) == 0);
	CHECK(sudoers_load(link, &rules, &error) == SUDOERS_BROKEN);
	CHECK_TEXT(error.reason, "it is a link to a file that is not there");
	CHECK(unlink(link) == 0);
	CHECK(symlink(link, link) == 0);
	CHECK(sudoers_load(link, &rules, &error) == SUDOERS_BROKEN);
	CHECK_TEXT(error.reason, "it has too many symbolic links");
	CHECK(unlink(link) == 0);
	write_file(path, good, strlen(good), 0440);

	/* A name that is there and leads to no file to read is wrong: through a file, too long, a socket. */
	(void)snprintf(link, sizeof(link), "%s/load-link", work);
	(void)snprintf(through, sizeof(through), "%s/x", path);
	CHECK(symlink(through, link) == 0);
	CHECK(sudoers_load(link, &rules, &error) == SUDOERS_BROKEN);
	CHECK_TEXT(error.reason, strerror(ENOTDIR));
	CHECK(unlink(link) == 0);
	memset(long_name, 'a', sizeof(long_name) - 1U);
	long_name[sizeof(long_name) - 1U] = '\0';
	CHECK(symlink(long_name, link) == 0);
	CHECK(sudoers_load(link, &rules, &error) == SUDOERS_BROKEN);
	CHECK_TEXT(error.reason, strerror(ENAMETOOLONG));
	CHECK(unlink(link) == 0);
	CHECK(mknod(link, S_IFSOCK | 0440, 0) == 0);
	CHECK(sudoers_load(link, &rules, &error) == SUDOERS_BROKEN);
	CHECK_TEXT(error.reason, strerror(ENXIO));
	CHECK(unlink(link) == 0);

	/* No name there: the failure says nothing of a file, which could not be looked at. */
	CHECK(sudoers_load(through, &rules, &error) == SUDOERS_UNREADABLE);
	CHECK_TEXT(error.reason, strerror(ENOTDIR));

	/* Too few descriptors says nothing of the file either, although the name is there. */
	CHECK(getrlimit(RLIMIT_NOFILE, &limit) == 0);
	few = limit;
	few.rlim_cur = 0;
	CHECK(setrlimit(RLIMIT_NOFILE, &few) == 0);
	result = sudoers_load(path, &rules, &error);
	CHECK(setrlimit(RLIMIT_NOFILE, &limit) == 0);
	CHECK(result == SUDOERS_UNREADABLE);
	CHECK_TEXT(error.reason, strerror(EMFILE));

	/* A directory and a FIFO. */
	CHECK(sudoers_load(work, &rules, &error) == SUDOERS_BROKEN);
	(void)snprintf(link, sizeof(link), "%s/load-fifo", work);
	(void)unlink(link);
	CHECK(mkfifo(link, 0440) == 0);
	CHECK(sudoers_load(link, &rules, &error) == SUDOERS_BROKEN);

	/* Not there, and not openable. */
	(void)snprintf(link, sizeof(link), "%s/no-such-file", work);
	CHECK(sudoers_load(link, &rules, &error) == SUDOERS_ABSENT);
	if (geteuid() != 0) {
		(void)chmod(path, 0);
		CHECK(sudoers_load(path, &rules, &error) == SUDOERS_UNREADABLE);
		(void)chmod(path, 0440);
	}

	/* Too large. */
	big = malloc(SUDOERS_FILE_MAX + 1U);
	if (big == NULL)
		exit(2);
	memset(big, '\n', SUDOERS_FILE_MAX + 1U);
	write_file(path, big, SUDOERS_FILE_MAX + 1U, 0440);
	CHECK(sudoers_load(path, &rules, &error) == SUDOERS_BROKEN);
	write_file(path, big, SUDOERS_FILE_MAX, 0440);
	CHECK(sudoers_load(path, &rules, &error) == SUDOERS_GOOD);
	free(big);
}

/* What -l shows: one line for each spec of the caller's rules. */
static void
test_list(void)
{
	struct sudoers_request request;
	FILE *stream;
	char *text;
	size_t size;
	int error;

	request_kei(&request);
	request.path = NULL;
	CHECK(parse("root ALL=(ALL:ALL) ALL\n"
	    "%wheel ALL=(ALL : ALL) ALL, NOPASSWD: /sbin/reboot, PASSWD: /bin/id \"\"\n"
	    "guest ALL=/x\n"
	    "kei ALL=!/bin/su, (:video, !%wheel) /a\\ b c\\,d, (guest) /e, () /f\n"
	    "kei, !kei ALL=/g\n") == EINVAL);
	CHECK(parse("root ALL=(ALL:ALL) ALL\n"
	    "%wheel ALL=(ALL : ALL) ALL, NOPASSWD: /sbin/reboot, PASSWD: /bin/id \"\"\n"
	    "guest ALL=/x\n"
	    "kei ALL=!/bin/su, (:video, !adm) /a\\ b c\\,d, (%wheel, !we\\!rd) /e, () /f\n"
	    "kei, !kei ALL=/g\n") == 0);
	stream = open_memstream(&text, &size);
	if (stream == NULL)
		exit(2);
	error = sudoers_list(&rules, &request, &test_lookup, stream);
	(void)fclose(stream);
	CHECK(error == 0);
	CHECK_TEXT(text,
	    "    (ALL : ALL) ALL\n"
	    "    (ALL : ALL) NOPASSWD: /sbin/reboot\n"
	    "    (ALL : ALL) /bin/id \"\"\n"
	    "    (root) !/bin/su\n"
	    "    (: video, !adm) /a\\ b c\\,d\n"
	    "    (%wheel, !we\\!rd) /e\n"
	    "    () /f\n");
	free(text);

	/* A control character is written so that it cannot end the line. */
	CHECK(parse("kei ALL=/c\033d\n") == 0);
	stream = open_memstream(&text, &size);
	if (stream == NULL)
		exit(2);
	CHECK(sudoers_list(&rules, &request, &test_lookup, stream) == 0);
	(void)fclose(stream);
	CHECK_TEXT(text, "    (root) /c\\033d\n");
	free(text);

	/* A look that fails stops the list. */
	CHECK(parse("%broken ALL=ALL\n") == 0);
	stream = open_memstream(&text, &size);
	if (stream == NULL)
		exit(2);
	CHECK(sudoers_list(&rules, &request, &test_lookup, stream) == EMFILE);
	(void)fclose(stream);
	free(text);
}

/* The canonical form of a path: its directory resolved, its name kept. */
static void
test_canonical(void)
{
	char base[4096];
	char path[8192];
	char real[4096];
	char result[8192];
	char long_name[10000];
	size_t length;

	(void)snprintf(base, sizeof(base), "%s/canonical", work);
	(void)mkdir(base, 0755);
	if (realpath(base, real) == NULL)
		exit(2);
	(void)snprintf(path, sizeof(path), "%s/dir", base);
	(void)mkdir(path, 0755);
	(void)snprintf(path, sizeof(path), "%s/link", base);
	(void)unlink(path);
	CHECK(symlink("dir", path) == 0);
	(void)snprintf(path, sizeof(path), "%s/loop", base);
	(void)unlink(path);
	CHECK(symlink("loop", path) == 0);
	(void)snprintf(path, sizeof(path), "%s/file", base);
	write_file(path, "x", 1U, 0644);

	/* Through a link of a directory; the last name is not looked at. */
	(void)snprintf(path, sizeof(path), "%s/link/absent", base);
	CHECK(command_canonical(path, result, sizeof(result)) == 0);
	(void)snprintf(long_name, sizeof(long_name), "%s/dir/absent", real);
	CHECK_TEXT(result, long_name);
	CHECK(command_canonical("/x", result, sizeof(result)) == 0);
	CHECK_TEXT(result, "/x");

	/* A directory that is not there, not one, a loop, or a name too long: there is none. */
	(void)snprintf(path, sizeof(path), "%s/none/x", base);
	CHECK(command_canonical(path, result, sizeof(result)) == ENOENT);
	(void)snprintf(path, sizeof(path), "%s/file/sub/x", base);
	CHECK(command_canonical(path, result, sizeof(result)) == ENOENT);
	(void)snprintf(path, sizeof(path), "%s/loop/x", base);
	CHECK(command_canonical(path, result, sizeof(result)) == ENOENT);
	length = strlen(base);
	memcpy(long_name, base, length);
	long_name[length] = '/';
	memset(long_name + length + 1U, 'a', 5000U);
	memcpy(long_name + length + 5001U, "/x", 3U);
	CHECK(command_canonical(long_name, result, sizeof(result)) == ENOENT);
}

/* The parser fed a good text with bytes broken: it ends, and nothing is read past. */
static void
test_broken_bytes(void)
{
	static const char *const sample =
	    "# a sample\n"
	    "Defaults timestamp_timeout=5, secure_path=\"/bin:/usr/bin\"\n"
	    "root ALL=(ALL:ALL) ALL\n"
	    "%wheel, !bob ALL = ( ALL , !root : video ) NOPASSWD: /bin/a b c\\,d, \\\n"
	    "  PASSWD: ALL, !/usr/sbin/x \"\"\n";
	struct sudoers_request request;
	unsigned long state;
	size_t length;
	size_t use;
	size_t position;
	char *text;
	int index;
	int changes;
	int change;
	int error;

	length = strlen(sample);
	text = malloc(length);
	if (text == NULL)
		exit(2);
	request_kei(&request);
	state = 12345UL;
	for (index = 0; index < TEST_MUTATIONS; index++) {
		memcpy(text, sample, length);
		changes = 1 + index % 3;
		for (change = 0; change < changes; change++) {
			state = state * 1103515245UL + 12345UL;
			position = (size_t)((state >> 8) % length);
			state = state * 1103515245UL + 12345UL;
			text[position] = (char)((state >> 8) % 256UL);
		}
		use = length;
		if (index % 7 == 0)
			use = (size_t)((state >> 16) % (length + 1UL));
		error = parse_bytes(text, use);
		if (error == 0)
			(void)sudoers_match(&rules, &request, &test_lookup, &answer);
	}
	CHECK(index == TEST_MUTATIONS);
	free(text);
}
