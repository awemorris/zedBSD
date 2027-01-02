/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of an account's change beside the compositor's collecting of
 * its ended children: the thread that makes the change waits for the tool it
 * started, and the event loop must not take that child's end from it.
 *
 * The event loop's part (main.c), the system extension (system.c) and
 * zedBSD's account backend (account-zedbsd.c) are the real ones; the tools are
 * shell scripts that end a moment after they have answered.  It is built and
 * run by tests/wayland-account-tool-host-test.sh.
 */

#ifndef MAIN_C
#define MAIN_C "userland/desktop/wayland/main.c"
#endif
#define main compositor_main
#include MAIN_C
#undef main

#include "userland/desktop/libkeiland/system/kl-system-protocol.h"

#include <pthread.h>
#include <stdatomic.h>

/* How many changes of each kind are made, for the two waits to meet. */
#define TEST_CHANGES	20U

static unsigned checks;
static unsigned failures;

/* The server, the client and its account object. */
static struct kwl_server server;
static struct kwl_client client;
static struct kwl_object account;

/* The job its thread runs, and whether it has run. */
static struct kwl_lane_job *job_given;
static const struct kwl_lane_ops *job_ops;
static pthread_t job_thread;
static atomic_int job_ran;

/* The result told to the client. */
static unsigned results;
static uint32_t result_value;

static void check(int condition, const char *name);
static void *job_run(void *argument);
static size_t put_string(unsigned char *bytes, size_t at, const char *text);
static uint32_t change(uint32_t opcode, const char *second);
static void case_changes(void);
static void case_other_child(void);

/* Runs the cases. */
int
main(
	void)
{
	int error;

	/* One client with an account object, and the loop's wake pipe. */
	error = pipe2(server.wake, O_NONBLOCK | O_CLOEXEC);
	if (error != 0)
		return 2;
	server.clients = &client;
	client.server = &server;
	client.number = 7U;
	client.objects = &account;
	account.client = &client;
	account.id = 20U;
	account.kind = KWL_SYSTEM_ACCOUNT;
	account.version = KL_SYSTEM_MANAGER_VERSION;

	/* The cases, and the result. */
	case_changes();
	case_other_child();
	printf("wayland-account-tool-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Each change that the tool made is told as made, and one it refused as refused. */
static void
case_changes(
	void)
{
	unsigned index;
	uint32_t result;

	for (index = 0U; index < TEST_CHANGES; index++) {
		result = change(KL_SYSTEM_ACCOUNT_ADMINISTER, "remove\nsecond\nkeep-home\n");
		check(result == KL_SYSTEM_RESULT_OK, "a removal the tool made");
	}
	for (index = 0U; index < TEST_CHANGES; index++) {
		result = change(KL_SYSTEM_ACCOUNT_SET_PASSWORD, "fresh");
		check(result == KL_SYSTEM_RESULT_OK, "a password the tool changed");
	}
	result = change(KL_SYSTEM_ACCOUNT_ADMINISTER, "refuse\n");
	check(result == KL_SYSTEM_RESULT_INVALID, "a change the tool refused");
}

/* Another child that ended during a change is collected by the pass after it, which the change's end wakes. */
static void
case_other_child(
	void)
{
	unsigned char byte;
	ssize_t got;
	pid_t child;
	pid_t waited;
	int status;

	child = fork();
	if (child == 0)
		_exit(0);
	do {
		got = read(server.wake[0], &byte, 1U);
	} while (got > 0);
	(void)change(KL_SYSTEM_ACCOUNT_ADMINISTER, "remove\nsecond\nkeep-home\n");
	check(child_signal != 0, "the child's note stays during the change");
	got = read(server.wake[0], &byte, 1U);
	check(got == 1, "the change's end wakes the loop");
	children_collect(&server);
	check(child_signal == 0, "the note is taken after the change");
	waited = waitpid(child, &status, WNOHANG);
	check(waited < 0 && errno == ECHILD, "the child is collected after the change");
}

/* Counts one check. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
	}
}

/* Makes one change as the loop does, a child's end noted at every pass; returns its result. */
static uint32_t
change(
	uint32_t opcode,
	const char *second)
{
	unsigned char bytes[256];
	size_t size;
	int error;
	int ran;

	/* The request, with the caller's password first. */
	memset(bytes, 0, sizeof(bytes));
	bytes[0] = 1U;
	size = put_string(bytes, 4U, "secret");
	size = put_string(bytes, size, second);
	results = 0U;
	result_value = UINT32_MAX;
	atomic_store(&job_ran, 0);
	error = kwl_system_request(&account, opcode, bytes, size);
	check(error == 0, "the request is taken");

	/* The passes until the thread is done; then its result is taken. */
	do {
		child_signal = 1;
		children_collect(&server);
		ran = atomic_load(&job_ran);
	} while (!ran);
	(void)pthread_join(job_thread, NULL);
	job_ops->done(&server, job_given);
	check(results == 1U, "one result");
	return result_value;
}

/* Puts a string as the wire has it: its length with the NUL, its bytes, and up to a word. */
static size_t
put_string(
	unsigned char *bytes,
	size_t at,
	const char *text)
{
	uint32_t length;

	length = (uint32_t)strlen(text) + 1U;
	memcpy(bytes + at, &length, sizeof(length));
	memcpy(bytes + at + 4U, text, length);
	return at + 4U + ((length + 3U) & ~(size_t)3U);
}

/* The change's thread. */
static void *
job_run(
	void *argument)
{
	(void)argument;
	job_ops->run(job_given);
	atomic_store(&job_ran, 1);
	return NULL;
}

/* The file I/O thread: one of its own for each job. */
int
kwl_io_file_submit(
	struct kwl_server *to,
	struct kwl_lane_job *job,
	const struct kwl_lane_ops *ops,
	uint64_t key)
{
	(void)to;
	(void)key;
	job_given = job;
	job_ops = ops;
	return pthread_create(&job_thread, NULL, job_run, NULL);
}

/* Keeps the result told to the client. */
int
kwl_emit(
	struct kwl_client *to,
	uint32_t id,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	(void)to;
	if (id == account.id && opcode == KL_SYSTEM_ACCOUNT_EVENT_RESULT && size >= 8U) {
		results++;
		memcpy(&result_value, (const unsigned char *)payload + 4, sizeof(result_value));
	}
	return 0;
}

/* The one object there is. */
struct kwl_object *
kwl_find(
	struct kwl_client *of,
	uint32_t id)
{
	(void)of;
	if (id != account.id)
		return NULL;
	return &account;
}

/* No child belongs to a part of the compositor. */
int kwl_ime_child_ended(struct kwl_server *of, long child) { (void)of; (void)child; return 0; }
int kwl_desktop_child_ended(struct kwl_server *of, long child) { (void)of; (void)child; return 0; }
int kwl_media_library_child(int64_t child, int status) { (void)child; (void)status; return 0; }
int kwl_record_child_ended(struct kwl_server *of, long child, int status) { (void)of; (void)child; (void)status; return 0; }
int kwl_online_daemons_child_ended(struct kwl_server *of, long child, int status) { (void)of; (void)child; (void)status; return 0; }
