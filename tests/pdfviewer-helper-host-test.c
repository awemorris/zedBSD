/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Starting and ending PDF Viewer's helper (pdfviewer/helper.h), and asking
 * it one question (pdfviewer/talk.h), on a Linux host.  The same program is
 * built four times, with PV_HELPER_PROGRAM naming the real keiland-pdf, a
 * file that is not there, /bin/false and a helper that misbehaves
 * (pdfviewer-fake-helper.c), and the argument says which: real, missing,
 * false or talk.  Run by pdfviewer-helper-host-test.sh.
 */

#include "helper.h"
#include "talk.h"

#include "base/os-child.h"
#include "userland/desktop/pdfhelper/protocol.h"
#include "userland/desktop/portable.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The longest an answer is waited for, in waits of TEST_WAIT_MS milliseconds. */
#define TEST_WAITS		1000
#define TEST_WAIT_MS		10

/* The starts and stops of the repeated case. */
#define TEST_ROUNDS		20

/*
 * The limits given to the questions, in milliseconds: the usual one, the one
 * of the header sent a byte at a time, and when the canceller gives up.
 */
#define TEST_LIMIT_MS		300U
#define TEST_SLOW_LIMIT_MS	2000U
#define TEST_CANCEL_MS		200

/* A number of pages that holds the page every case asks about. */
#define TEST_PAGES		100U

/* A case whose time is not looked at. */
#define TEST_ANY_MS		60000

/* How many checks have failed in this run; the exit status follows it. */
static int test_failures;

int main(int argc, char **argv);
static void test_real(void);
static void test_silent(void);
static void test_rounds(void);
static void test_missing(void);
static void test_false(void);
static void test_talk(void);
static void test_ask(uint32_t number, uint32_t page_count, unsigned limit_ms, int expected, long long least_ms, long long most_ms);
static void test_answer(const struct pdfp_message *reply, const unsigned char *payload);
static void *test_cancel_later(void *argument);
static void test_stopped(const struct pv_helper *helper);
static long test_descriptors(void);
static long long test_now_ms(void);
static long test_read(int descriptor, unsigned char *bytes, size_t length);
static void test_check(int holds, const char *what);

/*
 * Runs the cases of the program the helper was built to start.
 */
int
main(
	int argc,
	char **argv)
{
	const char *mode;
	int real;
	int missing;
	int failing;
	int talking;

	/* A hung case ends the program rather than the run. */
	(void)alarm(60U);

	/* Which program this build starts; each comparison is 0 for its own. */
	mode = "";
	if (argc == 2)
		mode = argv[1];
	real = strcmp(mode, "real");
	missing = strcmp(mode, "missing");
	failing = strcmp(mode, "false");
	talking = strcmp(mode, "talk");

	/* The cases of that program. */
	if (real == 0) {
		test_real();
		test_silent();
		test_rounds();
	} else if (missing == 0) {
		test_missing();
	} else if (failing == 0) {
		test_false();
	} else if (talking == 0) {
		test_talk();
	} else {
		test_check(0, "the argument is real, missing, false or talk");
	}

	/* A failed check fails the program. */
	if (test_failures != 0)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* The real helper answers an OPEN of an empty file, and stopping it twice leaves nothing. */
static void
test_real(void)
{
	struct pv_helper helper;
	struct pdfp_message open;
	struct pdfp_message reply;
	unsigned char request[PDFP_HEADER_SIZE];
	unsigned char answer[PDFP_HEADER_SIZE];
	long before;
	long after;
	long count;
	ssize_t written;
	pid_t waited;
	int cancel;
	int error;
	int decoded;

	/* Starts it, counting the descriptors before. */
	cancel = 0;
	before = test_descriptors();
	error = pv_helper_start(&helper, &cancel);
	test_check(error == 0, "the helper starts");
	if (error != 0)
		return;
	test_check(helper.cancel == &cancel, "the helper holds the cancel word");

	/* An OPEN of a file of no bytes, with no password. */
	memset(&open, 0, sizeof(open));
	open.kind = PDFP_OPEN;
	open.sequence = 1U;
	pdfp_encode(&open, request);
	written = write(helper.request_fd, request, sizeof(request));
	test_check(written == (ssize_t)sizeof(request), "the OPEN is written");

	/* An empty file is not a PDF. */
	count = test_read(helper.reply_fd, answer, sizeof(answer));
	test_check(count == (long)sizeof(answer), "the answer is a whole header");
	if (count == (long)sizeof(answer)) {
		decoded = pdfp_decode_reply(answer, &reply);
		test_check(decoded == 0, "the answer decodes");
		if (decoded == 0) {
			test_check(reply.kind == PDFP_OPENED, "the answer is OPENED");
			test_check(reply.status == PDFP_FORMAT, "the status is FORMAT");
		}
	}

	/* Stopped twice: no descriptor and no child is left. */
	pv_helper_stop(&helper);
	test_stopped(&helper);
	pv_helper_stop(&helper);
	test_stopped(&helper);
	after = test_descriptors();
	test_check(after == before, "no descriptor is left after stop");
	waited = waitpid(-1, NULL, WNOHANG);
	test_check(waited == -1 && errno == ECHILD, "no child is left after stop");
}

/* A helper that was sent nothing is stopped at once. */
static void
test_silent(void)
{
	struct pv_helper helper;
	long long start;
	long long end;
	int cancel;
	int error;

	/* Starts it and sends nothing. */
	cancel = 0;
	error = pv_helper_start(&helper, &cancel);
	test_check(error == 0, "the silent helper starts");
	if (error != 0)
		return;

	/* Stopping does not wait for it. */
	start = test_now_ms();
	pv_helper_stop(&helper);
	end = test_now_ms();
	test_check(end - start < 1000, "stop returns within a second");
	test_stopped(&helper);
}

/* Repeated starts and stops keep the number of descriptors. */
static void
test_rounds(void)
{
	struct pv_helper helper;
	long before;
	long after;
	int cancel;
	int round;
	int error;

	/* Starts and stops one helper after another. */
	cancel = 0;
	before = test_descriptors();
	for (round = 0; round < TEST_ROUNDS; round++) {
		error = pv_helper_start(&helper, &cancel);
		test_check(error == 0, "a repeated start succeeds");
		pv_helper_stop(&helper);
	}
	after = test_descriptors();
	test_check(after == before, "repeated rounds leave no descriptor");
}

/* A program that is not there is ECHILD and leaves nothing open. */
static void
test_missing(void)
{
	struct pv_helper helper;
	long before;
	long after;
	int cancel;
	int error;

	/* Tries to start it. */
	cancel = 0;
	before = test_descriptors();
	error = pv_helper_start(&helper, &cancel);
	test_check(error == ECHILD, "a missing program is ECHILD");
	test_stopped(&helper);
	after = test_descriptors();
	test_check(after == before, "a failed start leaves no descriptor");

	/* Stopping what never started does nothing. */
	pv_helper_stop(&helper);
	test_stopped(&helper);
}

/* A program that ends at once is started, reads as the end of the answers and is collected. */
static void
test_false(void)
{
	struct pv_helper helper;
	unsigned char answer[PDFP_HEADER_SIZE];
	long before;
	long after;
	long count;
	pid_t waited;
	int cancel;
	int error;

	/* Starts it. */
	cancel = 0;
	before = test_descriptors();
	error = pv_helper_start(&helper, &cancel);
	test_check(error == 0, "a program that fails still starts");
	if (error != 0)
		return;

	/* It says nothing, and its end of the answers closes. */
	count = test_read(helper.reply_fd, answer, sizeof(answer));
	test_check(count == 0, "the answers end with nothing read");

	/* Stop collects it. */
	pv_helper_stop(&helper);
	test_stopped(&helper);
	after = test_descriptors();
	test_check(after == before, "no descriptor is left after the failed program");
	waited = waitpid(-1, NULL, WNOHANG);
	test_check(waited == -1 && errno == ECHILD, "the failed program is collected");
}

/* One question to a helper that answers it, keeps silent, ends or lies. */
static void
test_talk(void)
{
	/* The right answer. */
	test_ask(1U, TEST_PAGES, TEST_LIMIT_MS, 0, 0, TEST_ANY_MS);

	/* Silence, and the end without a byte. */
	test_ask(2U, TEST_PAGES, TEST_LIMIT_MS, ETIMEDOUT, 300, 700);
	test_ask(3U, TEST_PAGES, TEST_LIMIT_MS, EPIPE, 0, TEST_ANY_MS);

	/* Another sequence number, a header trickled, and a header of nothing. */
	test_ask(4U, TEST_PAGES, TEST_LIMIT_MS, EPROTO, 0, TEST_ANY_MS);
	test_ask(5U, TEST_PAGES, TEST_SLOW_LIMIT_MS, ETIMEDOUT, 2000, 2500);
	test_ask(6U, TEST_PAGES, TEST_LIMIT_MS, EPROTO, 0, TEST_ANY_MS);

	/* A payload that stops short, and one that ends short. */
	test_ask(7U, TEST_PAGES, TEST_LIMIT_MS, ETIMEDOUT, 0, TEST_ANY_MS);
	test_ask(8U, TEST_PAGES, TEST_LIMIT_MS, EPIPE, 0, TEST_ANY_MS);

	/* Another page than asked. */
	test_ask(9U, TEST_PAGES, TEST_LIMIT_MS, EPROTO, 0, TEST_ANY_MS);

	/* Given up by another thread while the helper is silent. */
	test_ask(10U, TEST_PAGES, TEST_SLOW_LIMIT_MS, ECANCELED, TEST_CANCEL_MS, 400);

	/* A page asked of a document that has none. */
	test_ask(11U, 0U, TEST_LIMIT_MS, EPROTO, 0, TEST_ANY_MS);
}

/*
 * Starts the misbehaving helper, asks it for the size of page number (which
 * says how it behaves; 10 is also cancelled from another thread), checks what
 * came back and when, and that stopping it leaves nothing.
 */
static void
test_ask(
	uint32_t number,
	uint32_t page_count,
	unsigned limit_ms,
	int expected,
	long long least_ms,
	long long most_ms)
{
	struct pv_helper helper;
	struct pdfp_message request;
	struct pdfp_message reply;
	unsigned char *payload;
	unsigned char unread;
	pthread_t canceller;
	char what[128];
	long long start;
	long long passed;
	long before;
	long after;
	pid_t waited;
	int cancel;
	int cancelling;
	int created;
	int error;

	/* Starts it, counting the descriptors before. */
	cancel = 0;
	before = test_descriptors();
	error = pv_helper_start(&helper, &cancel);
	test_check(error == 0, "the misbehaving helper starts");
	if (error != 0)
		return;

	/* The size of one page, whose number is the case. */
	memset(&request, 0, sizeof(request));
	request.kind = PDFP_SIZES;
	request.sequence = 7U;
	request.first = number;
	request.count = 1U;

	/* The canceller of the tenth case starts with the clock. */
	cancelling = 0;
	start = test_now_ms();
	if (number == 10U) {
		created = pthread_create(&canceller, NULL, test_cancel_later, &cancel);
		test_check(created == 0, "the canceller starts");
		if (created == 0)
			cancelling = 1;
	}

	/* Asks, with a payload pointer that has to be set. */
	payload = &unread;
	error = pv_talk_ask(&helper, &request, page_count, limit_ms, &reply, &payload);
	passed = test_now_ms() - start;
	if (cancelling)
		(void)pthread_join(canceller, NULL);

	/* The result, and when it came. */
	(void)snprintf(what, sizeof(what), "case %u: result %d, expected %d", (unsigned)number, error, expected);
	test_check(error == expected, what);
	(void)snprintf(what, sizeof(what), "case %u: after %lld ms, expected %lld to %lld", (unsigned)number, passed, least_ms, most_ms);
	test_check(passed >= least_ms && passed <= most_ms, what);

	/* A payload only with an answer. */
	if (error == 0) {
		test_answer(&reply, payload);
		free(payload);
	} else {
		(void)snprintf(what, sizeof(what), "case %u: no payload", (unsigned)number);
		test_check(payload == NULL, what);
	}

	/* Stopped: no descriptor and no child is left. */
	pv_helper_stop(&helper);
	test_stopped(&helper);
	after = test_descriptors();
	(void)snprintf(what, sizeof(what), "case %u: no descriptor is left", (unsigned)number);
	test_check(after == before, what);
	waited = waitpid(-1, NULL, WNOHANG);
	(void)snprintf(what, sizeof(what), "case %u: no child is left", (unsigned)number);
	test_check(waited == -1 && errno == ECHILD, what);
}

/* The right answer carries one page's size. */
static void
test_answer(
	const struct pdfp_message *reply,
	const unsigned char *payload)
{
	float width;
	float height;

	/* The header of the answer. */
	test_check(reply->kind == PDFP_SIZES_REPLY, "the answer is SIZES_REPLY");
	test_check(reply->payload_length == PDFP_SIZES_ENTRY, "the payload is one entry");
	test_check(payload != NULL, "the payload is there");
	if (payload == NULL || reply->payload_length != PDFP_SIZES_ENTRY)
		return;

	/* The values as the helper sent them. */
	pdfp_size_decode(payload, &width, &height);
	test_check(width == 612.0f && height == 792.0f, "the page is 612 by 792");
}

/* Sets the cancel word, a moment after it is started. */
static void *
test_cancel_later(
	void *argument)
{
	struct timespec pause_time;
	int *cancel;

	/* Waits while the question waits for its answer. */
	pause_time.tv_sec = 0;
	pause_time.tv_nsec = TEST_CANCEL_MS * 1000000L;
	(void)nanosleep(&pause_time, NULL);

	/* The document is no longer wanted. */
	cancel = argument;
	portable_atomic_store(cancel, 1, PORTABLE_RELEASE);
	return NULL;
}

/* A stopped helper names no descriptor, no child and no cancel word. */
static void
test_stopped(
	const struct pv_helper *helper)
{
	/* Each field is back to nothing. */
	test_check(helper->request_fd == -1, "the request descriptor is -1");
	test_check(helper->reply_fd == -1, "the reply descriptor is -1");
	test_check(helper->slot_fd == -1, "the slot descriptor is -1");
	test_check(helper->child == NULL, "no child is held");
	test_check(helper->cancel == NULL, "no cancel word is held");
}

/* Counts the open descriptors (the one that reads the list is counted every time). */
static long
test_descriptors(void)
{
	struct dirent *entry;
	DIR *directory;
	long count;

	/* The list of this process's descriptors. */
	directory = opendir("/proc/self/fd");
	if (directory == NULL) {
		test_check(0, "the descriptors can be listed");
		return -1;
	}

	/* Counts every entry. */
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		count++;
	}
	(void)closedir(directory);

	/* Reports how many there are. */
	return count;
}

/* The monotonic clock, in milliseconds. */
static long long
test_now_ms(void)
{
	struct timespec now;

	/* Reads the clock, which does not jump. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Reports it in milliseconds. */
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/*
 * Reads until length bytes have come or the other end closed; returns the
 * bytes read, or -1 when neither happened in time or a read failed.
 */
static long
test_read(
	int descriptor,
	unsigned char *bytes,
	size_t length)
{
	struct wb_os_child_wait_item item;
	size_t done;
	size_t count;
	int wait;
	int error;

	/* One read after another, waiting while there is nothing. */
	done = 0U;
	for (wait = 0; wait < TEST_WAITS; wait++) {
		error = wb_os_child_read(descriptor, bytes + done, length - done, &count);
		if (error == 0) {
			if (count == 0U)
				return (long)done;
			done += count;
			if (done == length)
				return (long)done;
		} else if (error != EAGAIN) {
			return -1;
		}

		/* Waits a moment for more. */
		item.descriptor = descriptor;
		item.wants = WB_OS_CHILD_READABLE;
		item.found = 0U;
		(void)wb_os_child_wait(&item, 1U, TEST_WAIT_MS);
	}

	/* The time is over. */
	return -1;
}

/* Reports a check that does not hold and counts it. */
static void
test_check(
	int holds,
	const char *what)
{
	/* A check that holds says nothing. */
	if (holds)
		return;

	/* The failed one is named. */
	(void)printf("FAILED: %s\n", what);
	test_failures++;
}
