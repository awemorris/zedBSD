/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of which compositor's input devices sessiond makes its only
 * open (userland/desktop/sessiond/seat.c): the holder given alone has
 * EVIOCREVOKEOTHERS asked on each node before it is answered, and nobody
 * else does.
 *
 * The real seat.c is included.  Its open, ioctl, stat, chown, chmod and
 * opendir are the test's: an input node is /dev/null, the request is
 * recorded and answered as the case says, and no node of the host is looked
 * at or changed.
 *
 *   sh tests/sessiond-seat-alone-host-test.sh
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <uapi/gpu.h>
#include <uapi/input.h>
#include <uapi/system.h>

#include "sessiond.h"

static int test_open(const char *path, int flags, ...);
static int test_ioctl(int descriptor, unsigned long request, ...);
static DIR *test_opendir(const char *path);
static int test_stat(const char *path, struct stat *status);
static int test_chown(const char *path, uid_t owner, gid_t group);
static int test_chmod(const char *path, mode_t mode);

#define open			test_open
#define ioctl			test_ioctl
#define chown			test_chown
#define chmod			test_chmod
#define opendir(path)		test_opendir(path)
#define stat(path, status)	test_stat(path, status)
#include SEAT_ALONE_SEAT_C
#undef open
#undef ioctl
#undef chown
#undef chmod
#undef opendir
#undef stat

/* What the revoke request was answered with (0 done), and what the case saw. */
static int test_revoke_errno;
static unsigned test_revokes;
static unsigned test_opens;
static int test_virtual;
static int test_answered_before_revoke;

/* The compositor's end of the socket under test. */
static int test_compositor = -1;

/* The lines logged in the case. */
static char test_log[4096];

/* The failures of all cases. */
static unsigned test_failures;

/* The answer to one request: its line and whether a descriptor came. */
struct test_answer {
	char line[32];
	int descriptor;
};

static void test_check(int condition, const char *name, const char *what);
static int test_seat(void);
static void test_reset(void);
static void test_ask(int compositor, const char *line, struct test_answer *answer);
static void test_case(const char *name, int alone, int revoke_errno, unsigned revokes, const char *expected, int given);

/*
 * The cases, one after another on a seat that is reset between them.
 */
int
main(
	void)
{
	struct test_answer answer;
	int compositor;
	int other;
	int rdp;
	unsigned index;

	/* The holder given alone has the node made its own before the answer. */
	test_case("alone", 1, 0, 1U, "OK\n", 1);
	test_check(!test_answered_before_revoke, "alone", "the revoke comes before the answer");

	/* A holder that reads side by side with another does not. */
	test_case("shared", 0, 0, 0U, "OK\n", 1);

	/* A device gone at the revoke is not given. */
	test_case("gone", 1, ENODEV, 1U, "FAIL 19\n", 0);

	/* Another failure is logged and the node is given all the same. */
	test_case("refused", 1, ENOTTY, 1U, "OK\n", 1);
	test_check(strstr(test_log, "SESSIOND SEAT revoke node=event0 errno=25") != NULL, "refused", "the failure is logged");

	/* A compositor that does not hold the seat gets nothing and revokes nothing. */
	test_reset();
	compositor = test_seat();
	other = test_seat();
	sessiond_seat_hold(seat_sockets[0].descriptor, 1);
	test_ask(other, "OPEN event0\n", &answer);
	test_check(strcmp(answer.line, "FAIL 1\n") == 0 && answer.descriptor < 0, "other", "refused");
	test_check(test_revokes == 0U, "other", "nothing is revoked");
	(void)close(compositor);

	/* The remote desktop's seat reads its own device and revokes nothing. */
	test_reset();
	compositor = test_seat();
	rdp = test_seat();
	seat_sockets[1].rdp_only = 1;
	seat_sockets[1].rdp_event_index = 0;
	seat_sockets[1].rdp_owner_fd = -1;
	sessiond_seat_hold(seat_sockets[0].descriptor, 1);
	test_ask(rdp, "OPEN event0\n", &answer);
	test_check(strcmp(answer.line, "OK\n") == 0 && answer.descriptor >= 0, "rdp", "given");
	test_check(test_revokes == 0U, "rdp", "nothing is revoked");

	/* The seat's holder is refused the remote desktop's device, and revokes nothing. */
	test_ask(compositor, "OPEN event0\n", &answer);
	test_check(strcmp(answer.line, "FAIL 1\n") == 0, "reserved", "refused");
	test_check(test_revokes == 0U, "reserved", "nothing is revoked");

	/* A device that says it is the remote desktop's is refused without a revoke. */
	test_virtual = 1;
	test_ask(compositor, "OPEN event1\n", &answer);
	test_check(strcmp(answer.line, "FAIL 1\n") == 0 && answer.descriptor < 0, "virtual", "refused");
	test_check(test_revokes == 0U, "virtual", "nothing is revoked");

	/* The console's restore ends the holder, and with it alone. */
	test_reset();
	compositor = test_seat();
	sessiond_seat_hold(seat_sockets[0].descriptor, 1);
	sessiond_seat_restore();
	test_check(seat_holder == -1 && seat_alone == 0, "restore", "nobody holds, alone is cleared");

	/* A holder's socket that closes takes alone with it. */
	test_reset();
	compositor = test_seat();
	sessiond_seat_hold(seat_sockets[0].descriptor, 1);
	(void)close(compositor);
	for (index = 0U; index < 3U && seat_sockets[0].live; index++) {
		struct pollfd entries[SESSIOND_SEAT_SOCKETS];
		nfds_t count;

		count = sessiond_seat_poll_fill(entries, SESSIOND_SEAT_SOCKETS);
		if (poll(entries, count, 100) > 0)
			sessiond_seat_poll_done(entries, count);
	}
	test_check(seat_holder == -1 && seat_alone == 0, "closed", "nobody holds, alone is cleared");

	if (test_failures != 0U) {
		printf("sessiond-seat-alone-host-test: %u failure(s)\n", test_failures);
		return 1;
	}
	printf("sessiond-seat-alone-host-test: PASS\n");
	return 0;
}

/* Says whether one check of a case holds. */
static void
test_check(
	int condition,
	const char *name,
	const char *what)
{
	if (condition) {
		printf("  ok %s: %s\n", name, what);
		return;
	}
	printf("FAIL %s: %s\n", name, what);
	test_failures++;
}

/* A new seat socket; reports the compositor's end. */
static int
test_seat(
	void)
{
	int own;
	int child;
	int error;

	error = sessiond_seat_socket(&own, &child);
	if (error != 0) {
		printf("FAIL no seat socket errno=%d\n", error);
		exit(1);
	}
	test_compositor = child;
	return child;
}

/* A seat with no socket and no holder, and nothing recorded. */
static void
test_reset(
	void)
{
	unsigned index;

	for (index = 0U; index < SESSIOND_SEAT_SOCKETS; index++) {
		if (seat_sockets[index].live)
			(void)close(seat_sockets[index].descriptor);
		memset(&seat_sockets[index], 0, sizeof(seat_sockets[index]));
	}
	seat_holder = -1;
	seat_alone = 0;
	test_revoke_errno = 0;
	test_revokes = 0U;
	test_opens = 0U;
	test_virtual = 0;
	test_answered_before_revoke = 0;
	test_log[0] = '\0';
}

/* Sends one line on a compositor's end, has sessiond answer it, and takes the answer. */
static void
test_ask(
	int compositor,
	const char *line,
	struct test_answer *answer)
{
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct pollfd entries[SESSIOND_SEAT_SOCKETS];
	struct cmsghdr *message_control;
	struct msghdr header;
	struct iovec vector;
	nfds_t count;
	ssize_t length;

	/* The request, then sessiond's loop. */
	test_compositor = compositor;
	memset(answer, 0, sizeof(*answer));
	answer->descriptor = -1;
	length = write(compositor, line, strlen(line));
	if (length != (ssize_t)strlen(line)) {
		printf("FAIL request not sent\n");
		exit(1);
	}
	count = sessiond_seat_poll_fill(entries, SESSIOND_SEAT_SOCKETS);
	if (poll(entries, count, 1000) > 0)
		sessiond_seat_poll_done(entries, count);

	/* The answer, with its descriptor. */
	memset(&header, 0, sizeof(header));
	memset(&control, 0, sizeof(control));
	vector.iov_base = answer->line;
	vector.iov_len = sizeof(answer->line) - 1U;
	header.msg_iov = &vector;
	header.msg_iovlen = 1;
	header.msg_control = control.space;
	header.msg_controllen = sizeof(control.space);
	length = recvmsg(compositor, &header, MSG_DONTWAIT);
	if (length <= 0)
		return;
	message_control = CMSG_FIRSTHDR(&header);
	if (message_control != NULL && message_control->cmsg_type == SCM_RIGHTS)
		memcpy(&answer->descriptor, CMSG_DATA(message_control), sizeof(int));
}

/* One holder's OPEN event0 with the revoke answered as given. */
static void
test_case(
	const char *name,
	int alone,
	int revoke_errno,
	unsigned revokes,
	const char *expected,
	int given)
{
	struct test_answer answer;
	int compositor;

	test_reset();
	test_revoke_errno = revoke_errno;
	compositor = test_seat();
	sessiond_seat_hold(seat_sockets[0].descriptor, alone);
	test_ask(compositor, "OPEN event0\n", &answer);
	test_check(strcmp(answer.line, expected) == 0, name, "the answer");
	test_check((answer.descriptor >= 0) == (given != 0), name, "the descriptor");
	test_check(test_revokes == revokes, name, "the revoke requests");
	test_check(test_opens == 1U, name, "one node opened");
	if (answer.descriptor >= 0)
		(void)close(answer.descriptor);
}

/* An input node is /dev/null; other paths are not opened. */
static int
test_open(
	const char *path,
	int flags,
	...)
{
	(void)flags;
	if (strncmp(path, "/dev/input/", 11) != 0) {
		errno = ENOENT;
		return -1;
	}
	test_opens++;
	return open("/dev/null", O_RDONLY | O_CLOEXEC);
}

/* The node's identity, and the revoke answered as the case says. */
static int
test_ioctl(
	int descriptor,
	unsigned long request,
	...)
{
	struct pollfd entry;
	struct input_id *id;
	va_list arguments;
	void *argument;
	int ready;

	(void)descriptor;
	va_start(arguments, request);
	argument = va_arg(arguments, void *);
	va_end(arguments);

	/* The revoke: recorded, with whether the answer had gone already. */
	if (request == EVIOCREVOKEOTHERS) {
		test_revokes++;
		entry.fd = test_compositor;
		entry.events = POLLIN;
		entry.revents = 0;
		ready = poll(&entry, 1, 0);
		if (ready > 0)
			test_answered_before_revoke = 1;
		if (*(int *)argument != 0) {
			errno = EINVAL;
			return -1;
		}
		if (test_revoke_errno != 0) {
			errno = test_revoke_errno;
			return -1;
		}
		return 0;
	}

	/* What the device is: the remote desktop's virtual one when the case says. */
	if (request == EVIOCGID) {
		id = argument;
		memset(id, 0, sizeof(*id));
		id->bustype = BUS_USB;
		if (test_virtual) {
			id->bustype = BUS_VIRTUAL;
			id->vendor = 0x1D6B;
			id->product = 0x0001;
		}
		return 0;
	}
	errno = ENOTTY;
	return -1;
}

/* No directory of the host's devices is listed. */
static DIR *
test_opendir(
	const char *path)
{
	(void)path;
	errno = ENOENT;
	return NULL;
}

/* No node of the host's devices is there. */
static int
test_stat(
	const char *path,
	struct stat *status)
{
	(void)path;
	(void)status;
	errno = ENOENT;
	return -1;
}

static int
test_chown(
	const char *path,
	uid_t owner,
	gid_t group)
{
	(void)path;
	(void)owner;
	(void)group;
	return 0;
}

static int
test_chmod(
	const char *path,
	mode_t mode)
{
	(void)path;
	(void)mode;
	return 0;
}

/* The lines sessiond logs, kept for the case. */
void
sessiond_log(
	const char *format,
	...)
{
	char line[256];
	va_list arguments;
	size_t used;

	va_start(arguments, format);
	(void)vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	used = strlen(test_log);
	(void)snprintf(test_log + used, sizeof(test_log) - used, "%s\n", line);
}

/* The requests of seat.c's other sockets, which the cases do not send. */
long long
sessiond_milliseconds(
	void)
{
	return 0;
}

int
sessiond_read_request(
	int descriptor,
	char *line,
	size_t size,
	int timeout_ms,
	struct sessiond_fds *fds,
	int *cut)
{
	(void)descriptor;
	(void)line;
	(void)size;
	(void)timeout_ms;
	memset(fds, 0, sizeof(*fds));
	*cut = 0;
	return 0;
}

void sessiond_fds_close(struct sessiond_fds *fds) { fds->count = 0; }
void sessiond_power_account(struct sessiond_account *account) { (void)account; }
void sessiond_power_session(struct sessiond_account *account, int control, const char *what) { (void)account; (void)control; (void)what; }
void sessiond_sleep_forget(int control) { (void)control; }
void sessiond_service(const struct sessiond_account *account, int control, const char *arguments) { (void)account; (void)control; (void)arguments; }
void sessiond_rdp_user(const struct sessiond_account *account, int control, const char *arguments) { (void)account; (void)control; (void)arguments; }
void sessiond_admin_begin(int control, const struct sessiond_account *account, int locked) { (void)control; (void)account; (void)locked; }
int sessiond_admin_secret(int control, char *line) { (void)control; (void)line; return 0; }
void sessiond_admin_request(int control, const char *arguments, int cut, struct sessiond_fds *fds) { (void)control; (void)arguments; (void)cut; (void)fds; }
void sessiond_admin_lock(int control, int locked) { (void)control; (void)locked; }
void sessiond_admin_end(int control) { (void)control; }
