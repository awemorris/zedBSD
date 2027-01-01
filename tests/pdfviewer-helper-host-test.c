/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Starting and ending PDF Viewer's helper (pdfviewer/helper.h) on a Linux
 * host.  The same program is built three times, with PV_HELPER_PROGRAM
 * naming the real keiland-pdf, a file that is not there and /bin/false, and
 * the argument says which: real, missing or false.  Run by
 * pdfviewer-helper-host-test.sh.
 */

#include "helper.h"

#include "base/os-child.h"
#include "userland/desktop/pdfhelper/protocol.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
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

/* How many checks have failed in this run; the exit status follows it. */
static int test_failures;

int main(int argc, char **argv);
static void test_real(void);
static void test_silent(void);
static void test_rounds(void);
static void test_missing(void);
static void test_false(void);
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

	/* A hung case ends the program rather than the run. */
	(void)alarm(60U);

	/* Which program this build starts; each comparison is 0 for its own. */
	mode = "";
	if (argc == 2)
		mode = argv[1];
	real = strcmp(mode, "real");
	missing = strcmp(mode, "missing");
	failing = strcmp(mode, "false");

	/* The cases of that program. */
	if (real == 0) {
		test_real();
		test_silent();
		test_rounds();
	} else if (missing == 0) {
		test_missing();
	} else if (failing == 0) {
		test_false();
	} else {
		test_check(0, "the argument is real, missing or false");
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
