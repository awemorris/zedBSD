/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the checks of every backend against the fake one, with all it can do
 * and with less, and then what only the fake can bring about: a cut before or
 * after a change, planned errors, delays, a full or read-only server, links and
 * changes made by somebody else.
 *
 * Run through tests/remote-backend-host-test.sh.
 */

#include "tests/remote-backend-check.h"
#include "tests/remote-backend-fake.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The host of every fake server here. */
#define HOST	"fake"

/* The failures of the fake-only checks. */
static int fake_failures;

static int ask_nobody(void *context, const struct rf_question *question, struct rf_answer *answer);
static void expect_number(const char *what, long long got, long long want);
static int cut_fake(void *context);
static int stall_fake(void *context, int on);
static int run_contract(const char *label, const struct rf_fake_plan *plan);
static void *open_fake(const char *folder, int want);
static int open_file_on(void *server, const char *path, unsigned flags, struct rf_file **file);
static int write_text(void *server, struct rf_file *file, const char *text, int *unsure);
static int look_on(void *server, const char *path, int follow, struct rf_info *info);
static int count_each(void *context, const char *name, const struct rf_info *info);
static int browse_each(void *context, const char *name, const char *note);
static void test_cut_after_write(void);
static void test_cut_before_write(void);
static void test_planned_error(void);
static void test_delay(void);
static void test_read_only_and_room(void);
static void test_links_and_fold(void);
static void test_others(void);
static void test_open_and_browse(void);

/* The asker of every open here; nobody answers. */
static const struct rf_asker fake_asker = { ask_nobody, NULL };

/*
 * Runs the contract and the fake's own checks.
 */
int
main(
	void)
{
	struct rf_fake_plan plan;
	int failures;

	/* Everything the server can do. */
	rf_fake_plain(&plan);
	failures = run_contract("plain", &plan);

	/* Little it can do, with times of one second, and names without case. */
	rf_fake_plain(&plan);
	plan.can = RF_CAN_FOLD;
	plan.grain_ns = 1000000000UL;
	failures += run_contract("little", &plan);

	/* A slow server, so that calls overlap. */
	rf_fake_plain(&plan);
	plan.delay_ms = 1;
	failures += run_contract("slow", &plan);

	/* What only the fake can bring about. */
	test_cut_after_write();
	test_cut_before_write();
	test_planned_error();
	test_delay();
	test_read_only_and_room();
	test_links_and_fold();
	test_others();
	test_open_and_browse();

	failures += fake_failures;
	if (failures != 0) {
		printf("backend: %d failure(s)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("backend: all checks passed\n");
	return 0;
}

/* Nobody is there to answer a question. */
static int
ask_nobody(
	void *context,
	const struct rf_question *question,
	struct rf_answer *answer)
{
	(void)context;
	(void)question;
	(void)answer;

	return EAGAIN;
}

/* Records a failure when two numbers differ. */
static void
expect_number(
	const char *what,
	long long got,
	long long want)
{
	if (got != want) {
		printf("FAIL %s: got %lld, want %lld\n", what, got, want);
		fake_failures++;
	}
}

/* Cuts every connection of the fake server. */
static int
cut_fake(
	void *context)
{
	(void)context;
	rf_fake_cut(HOST);

	return 0;
}

/* Makes the fake server answer nothing. */
static int
stall_fake(
	void *context,
	int on)
{
	(void)context;
	rf_fake_stall(HOST, on);

	return 0;
}

/* Runs the contract's checks against a fresh server with this plan. */
static int
run_contract(
	const char *label,
	const struct rf_fake_plan *plan)
{
	struct rf_check check;
	int failures;

	rf_fake_reset(HOST);
	rf_fake_set(HOST, plan);

	memset(&check, 0, sizeof(check));
	check.backend = &rf_fake_backend;
	check.target.host = HOST;
	check.target.user = "";
	check.target.domain = "";
	check.target.place = "";
	check.target.folder = "";
	check.target.key_file = "";
	check.asker = &fake_asker;
	check.cut = cut_fake;
	check.stall = stall_fake;

	failures = rf_backend_check(&check);
	printf("backend: contract (%s): %d failure(s)\n", label, failures);

	return failures;
}

/* Opens a connection, expecting want; NULL when it did not open. */
static void *
open_fake(
	const char *folder,
	int want)
{
	struct rf_target target;
	struct rf_call call;
	void *server;
	int error;

	memset(&target, 0, sizeof(target));
	target.host = HOST;
	target.user = "";
	target.domain = "";
	target.place = "";
	target.folder = folder;
	target.key_file = "";

	rf_call_begin(&call, NULL, 30000, 0);
	server = NULL;
	error = rf_fake_backend.open(&target, &fake_asker, &call, &server);
	expect_number("open", error, want);
	if (error != 0)
		return NULL;

	return server;
}

/* Opens a file of a connection. */
static int
open_file_on(
	void *server,
	const char *path,
	unsigned flags,
	struct rf_file **file)
{
	struct rf_call call;
	struct rf_info info;
	int error;

	rf_call_begin(&call, NULL, 30000, 0);
	*file = NULL;
	error = rf_fake_backend.open_file(server, &call, path, flags, 0644, &info, file);

	return error;
}

/* Writes a text at the start of a file, and tells whether it is unsure. */
static int
write_text(
	void *server,
	struct rf_file *file,
	const char *text,
	int *unsure)
{
	struct rf_call call;
	int error;

	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.write(server, &call, file, 0, text, strlen(text));
	*unsure = call.unsure;

	return error;
}

/* Looks at a name. */
static int
look_on(
	void *server,
	const char *path,
	int follow,
	struct rf_info *info)
{
	struct rf_call call;
	int error;

	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.look(server, &call, path, follow, info);

	return error;
}

/* Counts the names of a list, and the ones that are of another kind. */
static int
count_each(
	void *context,
	const char *name,
	const struct rf_info *info)
{
	int *counts;

	counts = context;
	(void)name;
	counts[0]++;
	if (info->kind == RF_KIND_LINK)
		counts[1]++;
	if (info->kind == RF_KIND_OTHER)
		counts[2]++;

	return 0;
}

/* Counts the shares. */
static int
browse_each(
	void *context,
	const char *name,
	const char *note)
{
	int *count;

	count = context;
	(void)name;
	(void)note;
	(*count)++;

	return 0;
}

/* The next write cuts the connection after it is done: unsure, and the bytes are there. */
static void
test_cut_after_write(
	void)
{
	struct rf_fake_plan plan;
	struct rf_file *file;
	struct rf_info info;
	void *server;
	void *bytes;
	size_t size;
	int error;
	int unsure;
	int state;

	rf_fake_reset(HOST);
	error = rf_fake_put(HOST, "one", "1", 1, 0644, 1000);
	expect_number("put one", error, 0);
	error = rf_fake_put(HOST, "two", "2", 1, 0644, 1000);
	expect_number("put two", error, 0);
	error = rf_fake_put(HOST, "dir/three", "3", 1, 0644, 1000);
	expect_number("put three", error, 0);

	rf_fake_plain(&plan);
	plan.operation = "write";
	plan.cut = 2;
	rf_fake_set(HOST, &plan);

	server = open_fake("", 0);
	if (server == NULL)
		return;
	error = open_file_on(server, "one", RF_OPEN_WRITE | RF_OPEN_READ, &file);
	expect_number("open one", error, 0);
	error = write_text(server, file, "changed", &unsure);
	expect_number("cut write", error, ENOTCONN);
	expect_number("cut write unsure", unsure, 1);
	error = write_text(server, file, "again", &unsure);
	expect_number("write after cut", error, ENOTCONN);
	expect_number("write after cut sure", unsure, 0);
	error = look_on(server, "two", 0, &info);
	expect_number("look after cut", error, ENOTCONN);
	state = rf_fake_backend.state(server);
	expect_number("state after cut", state, ENOTCONN);
	rf_fake_backend.close(server);

	error = rf_fake_get(HOST, "one", &bytes, &size);
	expect_number("get one", error, 0);
	if (error == 0) {
		expect_number("written size", (long long)size, 7);
		expect_number("written bytes", memcmp(bytes, "changed", 7), 0);
		free(bytes);
	}

	/* The cut is once: a new connection writes. */
	server = open_fake("", 0);
	if (server == NULL)
		return;
	error = open_file_on(server, "one", RF_OPEN_WRITE, &file);
	expect_number("open one again", error, 0);
	error = write_text(server, file, "CHANGED", &unsure);
	expect_number("write after reopen", error, 0);
	rf_fake_backend.close(server);
}

/* A cut before the write leaves the file as it was, and nothing unsure. */
static void
test_cut_before_write(
	void)
{
	struct rf_fake_plan plan;
	struct rf_file *file;
	void *server;
	void *bytes;
	size_t size;
	int error;
	int unsure;

	rf_fake_reset(HOST);
	error = rf_fake_put(HOST, "one", "old", 3, 0644, 1000);
	expect_number("put", error, 0);

	rf_fake_plain(&plan);
	plan.operation = "write";
	plan.cut = 1;
	plan.after = 1;
	rf_fake_set(HOST, &plan);

	server = open_fake("", 0);
	if (server == NULL)
		return;
	error = open_file_on(server, "one", RF_OPEN_WRITE, &file);
	expect_number("open", error, 0);
	error = write_text(server, file, "new", &unsure);
	expect_number("first passes", error, 0);
	error = write_text(server, file, "XXX", &unsure);
	expect_number("second is cut", error, ENOTCONN);
	expect_number("cut before is sure", unsure, 0);
	rf_fake_backend.close(server);

	error = rf_fake_get(HOST, "one", &bytes, &size);
	expect_number("get", error, 0);
	if (error == 0) {
		expect_number("kept the first", memcmp(bytes, "new", 3), 0);
		free(bytes);
	}

	expect_number("writes counted", rf_fake_calls(HOST, "write"), 2);
}

/* A planned error answers instead of doing the operation, after the first few. */
static void
test_planned_error(
	void)
{
	struct rf_fake_plan plan;
	struct rf_info info;
	void *server;
	int error;

	rf_fake_reset(HOST);
	error = rf_fake_put(HOST, "f", "x", 1, 0644, 1000);
	expect_number("put", error, 0);

	rf_fake_plain(&plan);
	plan.operation = "look";
	plan.after = 2;
	plan.error = EACCES;
	rf_fake_set(HOST, &plan);

	server = open_fake("", 0);
	if (server == NULL)
		return;
	error = look_on(server, "f", 0, &info);
	expect_number("first look", error, 0);
	error = look_on(server, "f", 0, &info);
	expect_number("second look", error, 0);
	error = look_on(server, "f", 0, &info);
	expect_number("third look", error, EACCES);
	error = look_on(server, "f", 0, &info);
	expect_number("fourth look", error, EACCES);
	rf_fake_backend.close(server);
	expect_number("looks counted", rf_fake_calls(HOST, "look"), 4);
}

/* A delayed answer ends early when the call is given up or out of time. */
static void
test_delay(
	void)
{
	struct rf_fake_plan plan;
	struct rf_info info;
	struct rf_call call;
	atomic_int given_up;
	struct timespec start;
	struct timespec end;
	void *server;
	long long elapsed_ms;
	int error;

	rf_fake_reset(HOST);
	server = open_fake("", 0);
	if (server == NULL)
		return;

	rf_fake_plain(&plan);
	plan.delay_ms = 10000;
	rf_fake_set(HOST, &plan);

	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	rf_call_begin(&call, NULL, 100, 0);
	error = rf_fake_backend.look(server, &call, "", 0, &info);
	expect_number("delayed past deadline", error, ETIMEDOUT);
	atomic_store(&given_up, 1);
	rf_call_begin(&call, &given_up, 30000, 0);
	error = rf_fake_backend.look(server, &call, "", 0, &info);
	expect_number("delayed and given up", error, ECANCELED);
	(void)clock_gettime(CLOCK_MONOTONIC, &end);
	elapsed_ms = (long long)(end.tv_sec - start.tv_sec) * 1000 + (end.tv_nsec - start.tv_nsec) / 1000000;
	expect_number("neither waited the delay", elapsed_ms < 2000, 1);
	rf_fake_backend.close(server);
}

/* A read-only server and one that runs out of room. */
static void
test_read_only_and_room(
	void)
{
	struct rf_fake_plan plan;
	struct rf_abilities abilities;
	struct rf_file *file;
	struct rf_call call;
	void *server;
	uint64_t total;
	uint64_t left;
	char big[200];
	int error;
	int unsure;

	rf_fake_reset(HOST);
	error = rf_fake_put(HOST, "f", "x", 1, 0644, 1000);
	expect_number("put", error, 0);
	rf_fake_plain(&plan);
	plan.read_only = 1;
	rf_fake_set(HOST, &plan);

	server = open_fake("", 0);
	if (server == NULL)
		return;
	rf_fake_backend.abilities(server, &abilities);
	expect_number("says read only", abilities.read_only, 1);
	error = open_file_on(server, "f", RF_OPEN_WRITE, &file);
	expect_number("write open", error, EROFS);
	error = open_file_on(server, "g", RF_OPEN_WRITE | RF_OPEN_NEW, &file);
	expect_number("new file", error, EROFS);
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.make_folder(server, &call, "d", 0755);
	expect_number("make folder", error, EROFS);
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.remove_file(server, &call, "f");
	expect_number("remove", error, EROFS);
	error = open_file_on(server, "f", RF_OPEN_READ, &file);
	expect_number("read open", error, 0);
	rf_fake_backend.close(server);

	/* 100 bytes of room. */
	rf_fake_plain(&plan);
	plan.room = 100;
	rf_fake_set(HOST, &plan);
	server = open_fake("", 0);
	if (server == NULL)
		return;
	error = open_file_on(server, "f", RF_OPEN_WRITE, &file);
	expect_number("open f", error, 0);
	memset(big, 'b', sizeof(big) - 1);
	big[sizeof(big) - 1] = '\0';
	error = write_text(server, file, big, &unsure);
	expect_number("too big", error, ENOSPC);
	big[60] = '\0';
	error = write_text(server, file, big, &unsure);
	expect_number("fits", error, 0);
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.space(server, &call, &total, &left);
	expect_number("space", error, 0);
	expect_number("room left", (long long)left, 41);
	rf_fake_backend.close(server);
}

/* Links, followed or not, and names without case. */
static void
test_links_and_fold(
	void)
{
	struct rf_fake_plan plan;
	struct rf_info info;
	struct rf_call call;
	void *server;
	char target[64];
	int counts[3];
	int error;

	rf_fake_reset(HOST);
	error = rf_fake_put(HOST, "d/file", "body", 4, 0644, 1000);
	expect_number("put", error, 0);
	error = rf_fake_link(HOST, "tofile", "d/file");
	expect_number("link file", error, 0);
	error = rf_fake_link(HOST, "todir", "/d");
	expect_number("link folder", error, 0);
	error = rf_fake_link(HOST, "broken", "nothing");
	expect_number("link broken", error, 0);
	error = rf_fake_link(HOST, "loop", "loop");
	expect_number("link loop", error, 0);
	error = rf_fake_link(HOST, "d/up", "../d/file");
	expect_number("link up", error, 0);

	server = open_fake("", 0);
	if (server == NULL)
		return;
	error = look_on(server, "tofile", 0, &info);
	expect_number("look link", error, 0);
	expect_number("link kind", info.kind, RF_KIND_LINK);
	error = look_on(server, "tofile", 1, &info);
	expect_number("follow link", error, 0);
	expect_number("followed to the file", info.kind, RF_KIND_FILE);
	expect_number("followed size", (long long)info.size, 4);
	error = look_on(server, "todir/file", 0, &info);
	expect_number("through a link", error, 0);
	error = look_on(server, "d/up", 1, &info);
	expect_number("a link with ..", error, 0);
	error = look_on(server, "broken", 1, &info);
	expect_number("broken link", error, ENOENT);
	error = look_on(server, "loop", 1, &info);
	expect_number("loop", error, ELOOP);
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.read_link(server, &call, "tofile", target, sizeof(target));
	expect_number("read link", error, 0);
	if (error == 0)
		expect_number("target", strcmp(target, "d/file"), 0);
	memset(counts, 0, sizeof(counts));
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.list(server, &call, "", count_each, counts);
	expect_number("list", error, 0);
	expect_number("names", counts[0], 5);
	expect_number("links", counts[1], 4);
	rf_fake_backend.close(server);

	/* Without RF_CAN_FOLLOW_LINK a link is something else. */
	rf_fake_plain(&plan);
	plan.can = RF_CAN_FOLD;
	rf_fake_set(HOST, &plan);
	server = open_fake("", 0);
	if (server == NULL)
		return;
	memset(counts, 0, sizeof(counts));
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.list(server, &call, "", count_each, counts);
	expect_number("list without links", error, 0);
	expect_number("no links told", counts[1], 0);
	expect_number("links as other", counts[2], 4);
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.read_link(server, &call, "tofile", target, sizeof(target));
	expect_number("read link without", error, EOPNOTSUPP);

	/* Names without case. */
	error = look_on(server, "D/FILE", 0, &info);
	expect_number("folded look", error, 0);
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.make_folder(server, &call, "D", 0755);
	expect_number("folded make", error, EEXIST);
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.rename(server, &call, "d/file", "d/FILE", 0);
	expect_number("case only rename", error, 0);
	rf_fake_backend.close(server);
}

/* Changes made by somebody else are told by the change count, under the same id. */
static void
test_others(
	void)
{
	struct rf_info before;
	struct rf_info after;
	void *server;
	int error;

	rf_fake_reset(HOST);
	error = rf_fake_put(HOST, "f", "abc", 3, 0644, 1000);
	expect_number("put", error, 0);
	server = open_fake("", 0);
	if (server == NULL)
		return;
	error = look_on(server, "f", 0, &before);
	expect_number("look before", error, 0);
	expect_number("set time", (long long)before.modified.tv_sec, 1000);
	error = rf_fake_put(HOST, "f", "defg", 4, 0644, 2000);
	expect_number("put again", error, 0);
	error = look_on(server, "f", 0, &after);
	expect_number("look after", error, 0);
	expect_number("same id", after.id == before.id, 1);
	expect_number("other change", after.change != before.change, 1);
	expect_number("new size", (long long)after.size, 4);
	error = rf_fake_take(HOST, "f");
	expect_number("take", error, 0);
	error = look_on(server, "f", 0, &after);
	expect_number("taken", error, ENOENT);
	rf_fake_backend.close(server);
}

/* Opening a folder as the top, hosts that are not there, and browsing. */
static void
test_open_and_browse(
	void)
{
	struct rf_fake_plan plan;
	struct rf_info info;
	struct rf_call call;
	struct rf_target target;
	void *server;
	int count;
	int error;

	rf_fake_reset(HOST);
	error = rf_fake_put(HOST, "share/sub/f", "x", 1, 0644, 1000);
	expect_number("put", error, 0);
	error = rf_fake_put(HOST, "other/g", "x", 1, 0644, 1000);
	expect_number("put other", error, 0);

	server = open_fake("share/sub", 0);
	if (server != NULL) {
		error = look_on(server, "f", 0, &info);
		expect_number("paths from the folder", error, 0);
		rf_fake_backend.close(server);
	}

	(void)open_fake("missing", ENOENT);
	(void)open_fake("share/sub/f", ENOTDIR);

	memset(&target, 0, sizeof(target));
	target.host = "nowhere";
	target.user = "";
	target.domain = "";
	target.place = "";
	target.folder = "";
	target.key_file = "";
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.open(&target, &fake_asker, &call, &server);
	expect_number("unknown host", error, EADDRNOTAVAIL);

	rf_fake_plain(&plan);
	plan.can |= RF_CAN_BROWSE;
	rf_fake_set(HOST, &plan);
	server = open_fake("", 0);
	if (server == NULL)
		return;
	count = 0;
	rf_call_begin(&call, NULL, 30000, 0);
	error = rf_fake_backend.browse(server, &call, browse_each, &count);
	expect_number("browse", error, 0);
	expect_number("two shares", count, 2);
	rf_fake_backend.close(server);
}
