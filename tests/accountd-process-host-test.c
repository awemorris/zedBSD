/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for accountd's processes (userland/desktop/accountd), run as an
 * ordinary user: the daemon's start, its answers, its end, and the parent of
 * the network workers.
 *
 * Built twice by accountd-process-host-test.sh: with the daemon's worker.c
 * (modes "ids", "job", "client", "daemon"), and with SLEEPING_WORKER, where a
 * worker only sleeps (mode "limits").  The expected values are worked out from
 * the design: a request the daemon does not serve yet ends with result 6
 * (failed), a token of an account that does not exist with 5 (gone), a named
 * secret that was saved and erased with result 0 and protocol error 0; at
 * most 8 workers run at once, and a worker past its limit is killed.
 */

#include "userland/desktop/accountd/privsep.h"
#include "userland/desktop/accountd/protocol.h"
#include "userland/desktop/accountd/worker.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <keiland/keiland_online_account.h>

/* How many expectations failed; the exit status reports it. */
static unsigned failures;

/* Counts a failed expectation with its line and text. */
#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

static void check(int condition, int line, const char *text);
static void sleep_milliseconds(int count);
static int gone_within(pid_t process, int milliseconds);
#ifndef SLEEPING_WORKER
static int has_descriptor_link(pid_t process, const char *target);
static int parent_descriptors_ok(pid_t process, pid_t store, pid_t net);
static int core_limit_zero(pid_t process);
static int ask_list_ok(int descriptor, uint32_t request);
static int send_apple_sign_in(int descriptor, uint32_t request);
static pid_t wait_worker(pid_t net);
static void cleanup_pid(pid_t process);
static void wait_all_gone(const pid_t *pids, int *gone_out, unsigned count, int milliseconds);
static void wait_children(pid_t daemon, const char *directory, pid_t *store, pid_t *net);
static void daemon_sigkill_basic(const char *daemon, const char *base);
static void daemon_sigkill_worker(const char *daemon_sleeping, const char *base);
static void daemon_sigkill_restart(const char *daemon, const char *base);
static void daemon_sigkill_client(const char *daemon, const char *base);
static void daemon_sigkill(const char *daemon, const char *daemon_sleeping, const char *base);
#else
static void parent_gone(void);
#endif

#ifdef SLEEPING_WORKER
/* A worker that never answers: it waits until it is killed. */
int
ac_worker_run(
	int job)
{
	(void)job;
	for (;;)
		(void)pause();
}
#endif

/* Counts and reports one expectation. */
static void
check(
	int condition,
	int line,
	const char *text)
{
	if (!condition) {
		printf("line %d: %s\n", line, text);
		failures++;
	}
}

#ifdef SLEEPING_WORKER
/* The monotonic clock in milliseconds. */
static long long
milliseconds(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

#endif

/* Sleeps a while. */
static void
sleep_milliseconds(
	int count)
{
	struct timespec pause_for;

	pause_for.tv_sec = count / 1000;
	pause_for.tv_nsec = (long)(count % 1000) * 1000000L;
	(void)nanosleep(&pause_for, NULL);
}

/* The parent process ID of a process, from /proc, or -1. */
static pid_t
parent_of(
	pid_t process)
{
	char path[64];
	char text[512];
	const char *after;
	FILE *file;
	size_t got;
	char state;
	int parent;

	(void)snprintf(path, sizeof(path), "/proc/%ld/stat", (long)process);
	file = fopen(path, "r");
	if (file == NULL)
		return -1;
	got = fread(text, 1, sizeof(text) - 1U, file);
	(void)fclose(file);
	text[got] = '\0';
	after = strrchr(text, ')');
	if (after == NULL || sscanf(after + 1, " %c %d", &state, &parent) != 2 || state == 'Z')
		return -1;
	return (pid_t)parent;
}

/* Lists the living children of a process; returns how many. */
static unsigned
children_of(
	pid_t parent,
	pid_t *children,
	unsigned room)
{
	struct dirent *entry;
	DIR *directory;
	unsigned count;
	long number;
	pid_t of;

	count = 0;
	directory = opendir("/proc");
	if (directory == NULL)
		return 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		number = strtol(entry->d_name, NULL, 10);
		if (number <= 0)
			continue;
		of = parent_of((pid_t)number);
		if (of == parent && count < room)
			children[count++] = (pid_t)number;
	}
	(void)closedir(directory);
	return count;
}

/* Counts the descriptors of a process and reads where each points; returns the count. */
static unsigned
descriptors_of(
	pid_t process,
	char links[][256],
	int *numbers,
	unsigned room)
{
	struct dirent *entry;
	char path[320];
	DIR *directory;
	ssize_t length;
	unsigned count;
	long number;

	(void)snprintf(path, sizeof(path), "/proc/%ld/fd", (long)process);
	directory = opendir(path);
	if (directory == NULL)
		return 0;
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		number = strtol(entry->d_name, NULL, 10);
		if (count >= room)
			break;
		(void)snprintf(path, sizeof(path), "/proc/%ld/fd/%ld", (long)process, number);
		length = readlink(path, links[count], 255);
		if (length < 0)
			continue;
		links[count][length] = '\0';
		numbers[count] = (int)number;
		count++;
	}
	(void)closedir(directory);
	return count;
}

#ifndef SLEEPING_WORKER
/* Whether a process holds a descriptor whose /proc/fd link matches target. */
static int
has_descriptor_link(
	pid_t process,
	const char *target)
{
	static char links[64][256];
	int numbers[64];
	unsigned count;
	unsigned i;
	int differs;

	/* Scans every open descriptor of process for target. */
	count = descriptors_of(process, links, numbers, 64U);
	for (i = 0U; i < count; i++) {
		differs = strcmp(links[i], target);
		if (differs == 0)
			return 1;
	}

	/* Reports that no descriptor matched target. */
	return 0;
}

/*
 * Whether the starting process holds only 0 to 2 and fd 3 as the write end of
 * its life pipe, and both store and workers' parent hold that same pipe.
 */
static int
parent_descriptors_ok(
	pid_t process,
	pid_t store,
	pid_t net)
{
	static char links[64][256];
	char life_pipe[256];
	int numbers[64];
	unsigned count;
	unsigned i;
	int found_pipe;
	int differs;
	int has_store;
	int has_net;

	/* Starting process must hold exactly 0, 1, 2 and fd 3 (a pipe). */
	count = descriptors_of(process, links, numbers, 64U);
	if (count != 4U)
		return 0;

	/* Inspects every open descriptor number and saves fd 3's pipe target. */
	found_pipe = 0;
	life_pipe[0] = '\0';
	for (i = 0U; i < count; i++) {
		if (numbers[i] > 3)
			return 0;

		if (numbers[i] == 3) {
			differs = strncmp(links[i], "pipe:", 5U);
			if (differs != 0)
				return 0;
			(void)snprintf(life_pipe, sizeof(life_pipe), "%s", links[i]);
			found_pipe = 1;
		}
	}

	/* Requires fd 3 to be present as a pipe. */
	if (found_pipe == 0)
		return 0;

	/* Both store and workers' parent must share the starting process's life pipe. */
	has_store = has_descriptor_link(store, life_pipe);
	if (has_store == 0)
		return 0;
	has_net = has_descriptor_link(net, life_pipe);
	if (has_net == 0)
		return 0;

	/* Succeeded: descriptor layout matches the life pipe contract. */
	return 1;
}

/* Reports whether /proc/<pid>/limits shows soft and hard core file size limits both equal to 0. */
static int
core_limit_zero(
	pid_t process)
{
	char path[64];
	char line[256];
	char soft[32];
	char hard[32];
	FILE *file;
	int parsed;
	int soft_diff;
	int hard_diff;
	int match;

	/* Opens the process limits table in /proc. */
	(void)snprintf(path, sizeof(path), "/proc/%ld/limits", (long)process);
	file = fopen(path, "r");
	if (file == NULL)
		return 0;

	/* Searches for the Max core file size row and checks both soft and hard fields. */
	match = 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		soft_diff = strncmp(line, "Max core file size", 18U);
		if (soft_diff != 0)
			continue;
		parsed = sscanf(line + 18, " %31s %31s", soft, hard);
		if (parsed == 2) {
			soft_diff = strcmp(soft, "0");
			hard_diff = strcmp(hard, "0");
			if (soft_diff == 0 && hard_diff == 0)
				match = 1;
		}
		break;
	}
	(void)fclose(file);

	/* Reports whether both core limits were zero. */
	if (match == 0)
		return 0;

	/* Succeeded: soft and hard core limits are both 0. */
	return 1;
}

#endif

/* Whether a process is gone, waiting up to the given milliseconds. */
static int
gone_within(
	pid_t process,
	int milliseconds)
{
	int rounds;
	int i;
	int status;

	/* Polls existence and /proc state every 10 ms until gone or timed out. */
	rounds = (milliseconds + 9) / 10;
	if (rounds < 1)
		rounds = 1;
	for (i = 0; i < rounds; i++) {
		status = kill(process, 0);
		if (status != 0 && errno == ESRCH)
			return 1;
		if (parent_of(process) == -1)
			return 1;
		sleep_milliseconds(10);
	}

	/* Reports that the process is still running. */
	return 0;
}

/* Whether a process is gone, waiting up to two seconds. */
static int
gone(
	pid_t process)
{
	int vanished;

	/* Uses the standard two-second wait for normal shutdown checks. */
	vanished = gone_within(process, 2000);
	if (vanished != 0)
		return 1;

	/* Reports that the process did not end in time. */
	return 0;
}

/* Waits up to ten seconds for a child's exit; returns its status, or -1. */
static int
wait_exit(
	pid_t child)
{
	pid_t ended;
	int status;
	int i;

	for (i = 0; i < 1000; i++) {
		ended = waitpid(child, &status, WNOHANG);
		if (ended == child)
			return status;
		sleep_milliseconds(10);
	}
	return -1;
}

#ifndef SLEEPING_WORKER
/* Connects to the daemon's socket, or -1. */
static int
connect_daemon(
	const char *path)
{
	struct sockaddr_un address;
	struct timeval limit;
	int descriptor;
	int status;

	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path, sizeof(address.sun_path), "%s", path);
	descriptor = socket(AF_UNIX, SOCK_STREAM, 0);
	if (descriptor < 0)
		return -1;
	status = connect(descriptor, (struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		(void)close(descriptor);
		return -1;
	}
	limit.tv_sec = 5;
	limit.tv_usec = 0;
	(void)setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
	return descriptor;
}

/* Reads exactly size bytes; 0, or -1 at the end or a failure. */
static int
read_all(
	int descriptor,
	unsigned char *bytes,
	size_t size)
{
	size_t done;
	ssize_t got;

	done = 0;
	while (done < size) {
		got = read(descriptor, bytes + done, size - done);
		if (got <= 0)
			return -1;
		done += (size_t)got;
	}
	return 0;
}

/* Reads one frame and gives its header and its RESULT and ERRNO (-1: not there). */
static int
read_answer(
	int descriptor,
	struct acp_header *header,
	long *result,
	long *number)
{
	static unsigned char frame[ACP_FRAME_MAX];
	struct acp_reader reader;
	struct acp_item item;
	uint32_t value;
	int status;

	status = read_all(descriptor, frame, ACP_HEADER_SIZE);
	if (status != 0)
		return -1;
	if (acp_header_read(frame, header) != 0)
		return -1;
	status = read_all(descriptor, frame + ACP_HEADER_SIZE, header->length - ACP_HEADER_SIZE);
	if (status != 0)
		return -1;
	*result = -1;
	*number = -1;
	acp_read(&reader, frame + ACP_HEADER_SIZE, header->length - ACP_HEADER_SIZE);
	while (acp_next(&reader, &item) == 1) {
		if (item.tag == ACP_TAG_RESULT && acp_u32(&item, &value) == 0)
			*result = (long)value;
		if (item.tag == ACP_TAG_ERRNO && acp_u32(&item, &value) == 0)
			*number = (long)value;
	}
	return 0;
}

/* Makes a well-formed request of an operation; returns its length. */
static size_t
make_request(
	unsigned char *frame,
	size_t room,
	uint16_t op,
	uint32_t request)
{
	static const char *const id = "00112233445566778899aabbccddeeff";
	struct acp_writer writer;

	acp_begin(&writer, frame, room, op, request);
	switch (op) {
	case ACP_OP_TOKEN:
	case ACP_OP_SET_USES:
		acp_put_text(&writer, ACP_TAG_ID, id);
		acp_put_u32(&writer, ACP_TAG_USES, 1U);
		break;
	case ACP_OP_SIGN_IN:
		acp_put_u32(&writer, ACP_TAG_SERVICE, 3U);
		acp_put_u32(&writer, ACP_TAG_USES, 1U);
		break;
	case ACP_OP_REMOVE:
		acp_put_text(&writer, ACP_TAG_ID, id);
		break;
	case ACP_OP_SECRET_SAVE:
		acp_put_text(&writer, ACP_TAG_LABEL, "mail");
		acp_put_bytes(&writer, ACP_TAG_SECRET, "hidden", 6U);
		break;
	case ACP_OP_SECRET_LOAD:
	case ACP_OP_SECRET_ERASE:
		acp_put_text(&writer, ACP_TAG_LABEL, "mail");
		break;
	default:
		break;
	}
	return acp_end(&writer);
}

/* Whether the daemon closes a connection after some bytes. */
static int
closed_after(
	const char *path,
	const unsigned char *bytes,
	size_t length)
{
	unsigned char answer[64];
	ssize_t got;
	int descriptor;

	descriptor = connect_daemon(path);
	if (descriptor < 0)
		return 0;
	(void)send(descriptor, bytes, length, MSG_NOSIGNAL);
	got = read(descriptor, answer, sizeof(answer));
	(void)close(descriptor);
	return got == 0 || (got < 0 && errno == ECONNRESET);
}

/* Every request is answered as the daemon serves it, and a broken one closes its connection. */
static void
client_requests(
	const char *path)
{
	/* In this order: the secret is saved, loaded and erased again. */
	static const struct {
		uint16_t op;
		uint16_t answer;
		long result;
		long number;
	} rows[] = {
		{ ACP_OP_LIST, ACP_OP_ACCOUNTS, 0, -1 },
		{ ACP_OP_TOKEN, ACP_OP_END, 5, -1 },
		{ ACP_OP_SIGN_IN, ACP_OP_END, 26, -1 },
		{ ACP_OP_SET_USES, ACP_OP_END, 5, -1 },
		{ ACP_OP_REMOVE, ACP_OP_END, 5, -1 },
		{ ACP_OP_SECRET_SAVE, ACP_OP_END, 0, 0 },
		{ ACP_OP_SECRET_LOAD, ACP_OP_SECRET, -1, 0 },
		{ ACP_OP_SECRET_ERASE, ACP_OP_END, 0, 0 },
		{ ACP_OP_SECRET_LOAD, ACP_OP_END, 6, 1 },
		{ 100U, ACP_OP_END, 6, -1 },
	};
	unsigned char frame[512];
	unsigned char two[1024];
	struct acp_header header;
	long result;
	long number;
	size_t length;
	size_t i;
	size_t j;
	int descriptor;

	descriptor = connect_daemon(path);
	CHECK(descriptor >= 0);
	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		length = make_request(frame, sizeof(frame), rows[i].op, (uint32_t)(1000U + i));
		CHECK(length != 0);
		CHECK(send(descriptor, frame, length, MSG_NOSIGNAL) == (ssize_t)length);
		CHECK(read_answer(descriptor, &header, &result, &number) == 0);
		CHECK(header.op == rows[i].answer && header.request == 1000U + i);
		CHECK(result == rows[i].result && number == rows[i].number);
	}

	/* A cancel of a request that waits for nothing is not answered: the next answer is the list's. */
	length = make_request(frame, sizeof(frame), ACP_OP_CANCEL, 2000U);
	CHECK(send(descriptor, frame, length, MSG_NOSIGNAL) == (ssize_t)length);
	length = make_request(frame, sizeof(frame), ACP_OP_LIST, 2001U);
	CHECK(send(descriptor, frame, length, MSG_NOSIGNAL) == (ssize_t)length);
	CHECK(read_answer(descriptor, &header, &result, &number) == 0);
	CHECK(header.op == ACP_OP_ACCOUNTS && header.request == 2001U);

	/* A frame a byte at a time, and two frames in one write. */
	length = make_request(frame, sizeof(frame), ACP_OP_LIST, 7U);
	for (j = 0; j < length; j++) {
		CHECK(send(descriptor, frame + j, 1U, MSG_NOSIGNAL) == 1);
		sleep_milliseconds(1);
	}
	CHECK(read_answer(descriptor, &header, &result, &number) == 0 && header.request == 7U);
	memcpy(two, frame, length);
	memcpy(two + length, frame, length);
	CHECK(send(descriptor, two, 2U * length, MSG_NOSIGNAL) == (ssize_t)(2U * length));
	CHECK(read_answer(descriptor, &header, &result, &number) == 0 && result == 0);
	CHECK(read_answer(descriptor, &header, &result, &number) == 0 && result == 0);

	/* Another version, a length out of range, and a request missing its item. */
	length = make_request(frame, sizeof(frame), ACP_OP_LIST, 8U);
	frame[6] = 2;
	CHECK(closed_after(path, frame, length));
	frame[6] = 1;
	frame[0] = 8;
	CHECK(closed_after(path, frame, length));
	frame[0] = 0;
	frame[1] = 0;
	frame[2] = 2;
	CHECK(closed_after(path, frame, length));
	length = make_request(frame, sizeof(frame), ACP_OP_LIST, 9U);
	frame[4] = ACP_OP_TOKEN;
	CHECK(closed_after(path, frame, length));

	/* The earlier connection still works. */
	length = make_request(frame, sizeof(frame), ACP_OP_LIST, 10U);
	CHECK(send(descriptor, frame, length, MSG_NOSIGNAL) == (ssize_t)length);
	CHECK(read_answer(descriptor, &header, &result, &number) == 0 && header.request == 10U);
	(void)close(descriptor);
}

/* The rule that picks a user's or a group's number. */
static void
ids_rule(
	void)
{
	long chosen;

	chosen = 0;
	CHECK(ac_ids_pick(82, 82, "_account", "_account", &chosen) == 0 && chosen == 82);
	chosen = 0;
	CHECK(ac_ids_pick(82, -1, NULL, "_account", &chosen) == 0 && chosen == 82);
	chosen = 0;
	CHECK(ac_ids_pick(82, -1, "someone", "_account", &chosen) == EEXIST);
	chosen = 0;
	CHECK(ac_ids_pick(82, 500, "someone", "_account", &chosen) == 0 && chosen == 500);
}

#endif

/* The parent of the workers on a channel of its own, forked as the daemon forks it. */
static pid_t
start_parent(
	int *channel)
{
	int kept[1];
	pid_t child;

	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, channel) == 0);
	(void)fflush(stdout);
	child = fork();
	if (child == 0) {
		kept[0] = channel[1];
		ac_keep_with_standard(kept, 1U);
		ac_net_run(kept[0]);
		_exit(0);
	}
	(void)close(channel[1]);
	return child;
}

/* Sends a job and gives the test's end of its socket. */
static int
send_job(
	int channel,
	uint32_t serial,
	uint32_t seconds)
{
	int job[2];

	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, job) == 0);
	CHECK(ac_job_send(channel, serial, seconds, job[1]) == 0);
	(void)close(job[1]);
	return job[0];
}

/* Whether a descriptor's other end closes within some milliseconds. */
static int
ends_within(
	int descriptor,
	int wait)
{
	struct pollfd watched;
	char byte;

	watched.fd = descriptor;
	watched.events = POLLIN;
	watched.revents = 0;
	if (poll(&watched, 1, wait) <= 0)
		return 0;
	return read(descriptor, &byte, 1) == 0;
}

#ifndef SLEEPING_WORKER
/* Sends one datagram with descriptors to the parent, to check that it is dropped. */
static void
send_datagram(
	int channel,
	size_t bytes,
	const int *descriptors,
	unsigned count)
{
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(4 * sizeof(int))];
	} control;
	unsigned char data[16];
	struct cmsghdr *part;
	struct msghdr message;
	struct iovec vector;

	memset(data, 0, sizeof(data));
	data[4] = 60;
	memset(&message, 0, sizeof(message));
	memset(&control, 0, sizeof(control));
	vector.iov_base = data;
	vector.iov_len = bytes;
	message.msg_iov = &vector;
	message.msg_iovlen = 1;
	message.msg_control = control.space;
	message.msg_controllen = CMSG_SPACE(count * sizeof(int));
	part = CMSG_FIRSTHDR(&message);
	part->cmsg_level = SOL_SOCKET;
	part->cmsg_type = SCM_RIGHTS;
	part->cmsg_len = CMSG_LEN(count * sizeof(int));
	memcpy(CMSG_DATA(part), descriptors, count * sizeof(int));
	CHECK(sendmsg(channel, &message, 0) == (ssize_t)bytes);
}

/* Sends a JOB_SIGN_IN request to a worker socket; no client is set up on the host. */
static void
send_sign_in_job(
	int job,
	uint32_t request)
{
	struct acp_writer writer;
	unsigned char frame[128];
	size_t length;

	acp_begin(&writer, frame, sizeof(frame), ACP_OP_JOB_SIGN_IN, request);
	acp_put_u32(&writer, ACP_TAG_SERVICE, 3U);
	acp_put_u32(&writer, ACP_TAG_USES, 1U);
	length = acp_end(&writer);
	CHECK(length != 0);
	CHECK(send(job, frame, length, MSG_NOSIGNAL) == (ssize_t)length);
}

/* One job through the parent: its worker answers "not set up" and the socket ends. */
static void
job_result(
	void)
{
	struct acp_header header;
	long result;
	long number;
	pid_t parent;
	int channel[2];
	int job;
	int other[2];
	int two[2];
	int status;

	parent = start_parent(channel);
	job = send_job(channel[0], 3U, 60U);
	send_sign_in_job(job, 3U);
	CHECK(read_answer(job, &header, &result, &number) == 0);
	CHECK(header.op == ACP_OP_JOB_RESULT && result == 26 && number == -1);
	CHECK(ends_within(job, 2000));
	(void)close(job);

	/* A short datagram, and one with two sockets: dropped, and no worker answers. */
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, other) == 0);
	send_datagram(channel[0], 7U, &other[1], 1U);
	(void)close(other[1]);
	CHECK(ends_within(other[0], 2000));
	(void)close(other[0]);
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, two) == 0);
	send_datagram(channel[0], 8U, two, 2U);
	(void)close(two[1]);
	CHECK(ends_within(two[0], 2000));
	(void)close(two[0]);

	/* The parent still serves, and ends when told. */
	job = send_job(channel[0], 4U, 60U);
	send_sign_in_job(job, 4U);
	CHECK(read_answer(job, &header, &result, &number) == 0 && result == 26);
	(void)close(job);
	(void)kill(parent, SIGTERM);
	status = wait_exit(parent);
	CHECK(status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	(void)close(channel[0]);
}
#else
/* Eight workers run and the ninth is turned away; a worker past its limit is killed; none outlives the parent. */
static void
job_limits(
	void)
{
	static char links[64][256];
	int numbers[64];
	pid_t workers[16];
	int jobs[10];
	long long before;
	long long took;
	unsigned count;
	unsigned found;
	unsigned i;
	unsigned j;
	pid_t parent;
	int channel[2];
	int status;
	int quick;

	parent = start_parent(channel);
	for (i = 0; i < 8U; i++)
		jobs[i] = send_job(channel[0], i, 60U);
	sleep_milliseconds(300);
	for (i = 0; i < 8U; i++)
		CHECK(!ends_within(jobs[i], 0));
	count = children_of(parent, workers, 16U);
	CHECK(count == 8U);

	/* A worker holds the standard three and its job's socket, as 3. */
	for (i = 0; i < count; i++) {
		found = descriptors_of(workers[i], links, numbers, 64U);
		CHECK(found == 4U);
		for (j = 0; j < found; j++) {
			CHECK(numbers[j] <= 3);
			if (numbers[j] == 3)
				CHECK(strncmp(links[j], "socket:", 7U) == 0);
		}
	}

	/* The parent holds the standard three, the channel and its pipe. */
	found = descriptors_of(parent, links, numbers, 64U);
	CHECK(found == 6U);

	/* The ninth is turned away at once. */
	jobs[8] = send_job(channel[0], 8U, 60U);
	CHECK(ends_within(jobs[8], 2000));
	CHECK(children_of(parent, workers, 16U) == 8U);
	for (i = 0; i < 8U; i++)
		CHECK(!ends_within(jobs[i], 0));
	(void)close(jobs[8]);
	status = kill(parent, SIGTERM);
	CHECK(status == 0);
	status = wait_exit(parent);
	CHECK(status >= 0 && WIFEXITED(status));
	for (i = 0; i < 8U; i++) {
		CHECK(ends_within(jobs[i], 2000));
		(void)close(jobs[i]);
		CHECK(gone(workers[i]));
	}
	(void)close(channel[0]);

	/* A limit of one second ends the worker after about a second, the other stays. */
	parent = start_parent(channel);
	before = milliseconds();
	quick = send_job(channel[0], 1U, 1U);
	jobs[0] = send_job(channel[0], 2U, 60U);
	CHECK(ends_within(quick, 5000));
	took = milliseconds() - before;
	CHECK(took >= 900 && took <= 3000);
	CHECK(!ends_within(jobs[0], 0));
	CHECK(children_of(parent, workers, 16U) == 1U);
	(void)close(quick);

	/* Its slot is free again. */
	for (i = 1; i < 8U; i++)
		jobs[i] = send_job(channel[0], 10U + i, 60U);
	sleep_milliseconds(300);
	for (i = 0; i < 8U; i++)
		CHECK(!ends_within(jobs[i], 0));
	(void)kill(parent, SIGTERM);
	(void)wait_exit(parent);
	for (i = 0; i < 8U; i++)
		(void)close(jobs[i]);
	(void)close(channel[0]);
}

/*
 * A process that stands for the store holds the pipe's only write end and the
 * channel; when it is killed, the parent of the workers ends and takes its
 * workers with it, though nobody tells it to.
 */
static void
store_gone(
	void)
{
	pid_t workers[4];
	unsigned count;
	pid_t parent;
	pid_t holder;
	int channel[2];
	int report[2];
	int life[2];
	int kept[2];
	int status;
	int job;
	char byte;

	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, channel) == 0);
	CHECK(pipe(life) == 0);
	CHECK(pipe(report) == 0);
	(void)fflush(stdout);
	parent = fork();
	if (parent == 0) {
		(void)close(report[0]);
		(void)close(report[1]);
		kept[0] = channel[1];
		kept[1] = life[0];
		ac_keep_with_standard(kept, 2U);
		ac_net_run_with_store(kept[0], kept[1], -1);
		_exit(0);
	}
	holder = fork();
	if (holder == 0) {
		(void)close(channel[1]);
		(void)close(life[0]);
		(void)close(report[0]);
		job = send_job(channel[0], 1U, 60U);
		(void)job;
		(void)!write(report[1], "", 1);
		for (;;)
			(void)pause();
	}
	(void)close(channel[0]);
	(void)close(channel[1]);
	(void)close(life[0]);
	(void)close(life[1]);
	(void)close(report[1]);
	CHECK(read(report[0], &byte, 1) == 1);
	sleep_milliseconds(300);
	count = children_of(parent, workers, 4U);
	CHECK(count == 1U);
	status = waitpid(parent, NULL, WNOHANG);
	CHECK(status == 0);

	/* The stand-in goes without a word. */
	CHECK(kill(holder, SIGKILL) == 0);
	(void)waitpid(holder, NULL, 0);
	status = wait_exit(parent);
	CHECK(status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	if (status < 0)
		(void)kill(parent, SIGKILL);
	if (count == 1U)
		CHECK(gone(workers[0]));
	(void)close(report[0]);
}

/*
 * Even while the store stand-in stays alive holding life[1], closing the
 * starting process's life pipe ends the workers' parent and its worker.
 */
static void
parent_gone(
	void)
{
	pid_t workers[4];
	unsigned count;
	pid_t parent;
	pid_t holder;
	pid_t starter;
	int channel[2];
	int report[2];
	int life[2];
	int parent_life[2];
	int kept[3];
	int status;
	int job;
	char byte;

	/* Sets up channel, store life pipe, starting-process life pipe and readiness pipe. */
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, channel) == 0);
	CHECK(pipe(life) == 0);
	CHECK(pipe(parent_life) == 0);
	CHECK(pipe(report) == 0);
	(void)fflush(stdout);

	/* Forks the workers' parent watching both life pipes. */
	parent = fork();
	if (parent == 0) {
		(void)close(report[0]);
		(void)close(report[1]);
		kept[0] = channel[1];
		kept[1] = life[0];
		kept[2] = parent_life[0];
		ac_keep_with_standard(kept, 3U);
		ac_net_run_with_store(kept[0], kept[1], kept[2]);
		_exit(0);
	}

	/* Forks the store stand-in: keeps channel[0] and life[1], NOT parent_life[1]. */
	holder = fork();
	if (holder == 0) {
		(void)close(channel[1]);
		(void)close(life[0]);
		(void)close(parent_life[0]);
		(void)close(parent_life[1]);
		(void)close(report[0]);
		job = send_job(channel[0], 1U, 60U);
		(void)job;
		(void)!write(report[1], "", 1);
		for (;;)
			(void)pause();
	}

	/* Forks the starting-process stand-in holding the sole write end of parent_life. */
	starter = fork();
	if (starter == 0) {
		(void)close(channel[0]);
		(void)close(channel[1]);
		(void)close(life[0]);
		(void)close(life[1]);
		(void)close(parent_life[0]);
		(void)close(report[0]);
		(void)close(report[1]);
		for (;;)
			(void)pause();
	}

	/* Closes every test-process copy of the pipes so only starter holds parent_life[1]. */
	(void)close(channel[0]);
	(void)close(channel[1]);
	(void)close(life[0]);
	(void)close(life[1]);
	(void)close(parent_life[0]);
	(void)close(parent_life[1]);
	(void)close(report[1]);
	CHECK(read(report[0], &byte, 1) == 1);
	sleep_milliseconds(300);
	count = children_of(parent, workers, 4U);
	CHECK(count == 1U);
	status = waitpid(parent, NULL, WNOHANG);
	CHECK(status == 0);

	/* Killing only starter ends parent and its worker while holder is still alive. */
	CHECK(kill(starter, SIGKILL) == 0);
	(void)waitpid(starter, NULL, 0);
	status = wait_exit(parent);
	CHECK(status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	if (status < 0)
		(void)kill(parent, SIGKILL);
	if (count == 1U)
		CHECK(gone(workers[0]));
	(void)kill(holder, SIGKILL);
	(void)waitpid(holder, NULL, 0);
	(void)close(report[0]);
}
#endif

#ifndef SLEEPING_WORKER
/* Starts the daemon and waits until it listens; -1 when it did not. */
static pid_t
start_daemon(
	const char *daemon,
	const char *directory,
	const char *socket_path,
	const char *log)
{
	pid_t child;
	int descriptor;
	int output;
	int i;

	(void)fflush(stdout);
	child = fork();
	if (child == 0) {
		output = open(log, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (output >= 0) {
			(void)dup2(output, 1);
			(void)dup2(output, 2);
			(void)close(output);
		}
		execl(daemon, daemon, "-d", "-s", socket_path, "-D", directory, (char *)NULL);
		_exit(127);
	}
	for (i = 0; i < 1000; i++) {
		descriptor = connect_daemon(socket_path);
		if (descriptor >= 0) {
			(void)close(descriptor);
			return child;
		}
		sleep_milliseconds(10);
	}
	return -1;
}

/* Tells the daemon's two children apart: the store holds the users' directory. */
static void
find_children(
	pid_t daemon,
	const char *directory,
	pid_t *store,
	pid_t *net)
{
	static char links[64][256];
	int numbers[64];
	pid_t children[8];
	char users[1100];
	unsigned count;
	unsigned found;
	unsigned i;
	unsigned j;

	(void)snprintf(users, sizeof(users), "%s/users", directory);
	*store = -1;
	*net = -1;
	count = children_of(daemon, children, 8U);
	CHECK(count == 2U);
	for (i = 0; i < count; i++) {
		found = descriptors_of(children[i], links, numbers, 64U);
		for (j = 0; j < found; j++) {
			if (strcmp(links[j], users) == 0)
				break;
		}
		if (j < found)
			*store = children[i];
		else
			*net = children[i];
	}
	CHECK(*store > 0 && *net > 0);
}

/* The mode and the size of a file. */
static void
file_is(
	const char *path,
	mode_t mode,
	long size)
{
	struct stat state;

	if (stat(path, &state) != 0) {
		CHECK(0 && "missing file");
		return;
	}
	CHECK((state.st_mode & 07777) == mode);
	if (size >= 0)
		CHECK((long)state.st_size == size);
}

/* Reads the key file. */
static void
read_key(
	const char *path,
	unsigned char *bytes)
{
	int descriptor;

	memset(bytes, 0, 40U);
	descriptor = open(path, O_RDONLY);
	CHECK(descriptor >= 0);
	if (descriptor < 0)
		return;
	CHECK(read(descriptor, bytes, 40U) == 40);
	(void)close(descriptor);
}

/* The daemon starts, answers, and ends with its processes however it is ended. */
static void
daemon_life(
	const char *daemon,
	const char *base)
{
	char directory[1024];
	char socket_path[1100];
	char key_path[1100];
	char users_path[1100];
	char log[1100];
	unsigned char first[40];
	unsigned char second[40];
	struct stat state;
	pid_t process;
	pid_t store;
	pid_t net;
	int status;
	int round;

	(void)snprintf(directory, sizeof(directory), "%s/db", base);
	(void)snprintf(socket_path, sizeof(socket_path), "%s/sock", base);
	(void)snprintf(key_path, sizeof(key_path), "%s/key", directory);
	(void)snprintf(users_path, sizeof(users_path), "%s/users", directory);
	(void)snprintf(log, sizeof(log), "%s/daemon.log", base);
	for (round = 0; round < 3; round++) {
		process = start_daemon(daemon, directory, socket_path, log);
		CHECK(process > 0);
		if (process < 0)
			return;
		if (round == 0) {
			file_is(socket_path, 0666, -1);
			file_is(directory, 0711, -1);
			file_is(key_path, 0600, 40);
			file_is(users_path, 0700, -1);
			read_key(key_path, first);
		} else {
			read_key(key_path, second);
			CHECK(memcmp(first, second, sizeof(first)) == 0);
		}
		client_requests(socket_path);
		sleep_milliseconds(200);
		find_children(process, directory, &store, &net);
		CHECK(parent_descriptors_ok(process, store, net));
		CHECK(core_limit_zero(process));
		CHECK(core_limit_zero(store));
		CHECK(core_limit_zero(net));
		CHECK(waitpid(process, &status, WNOHANG) == 0);

		/*
		 * The store goes, the workers' parent goes, or the daemon is told to
		 * end.  The first time the starting process is stopped, so that the
		 * workers' parent has to learn of the store's end by itself.
		 */
		if (round == 0) {
			CHECK(kill(process, SIGSTOP) == 0);
			CHECK(store > 0 && kill(store, SIGKILL) == 0);
			CHECK(net > 0 && gone(net));
			CHECK(kill(process, SIGCONT) == 0);
		} else if (round == 1) {
			CHECK(net > 0 && kill(net, SIGKILL) == 0);
		} else {
			CHECK(kill(process, SIGTERM) == 0);
		}
		status = wait_exit(process);
		CHECK(status >= 0 && WIFEXITED(status));

		/* Nothing stays behind a failed run. */
		if (status < 0) {
			(void)kill(process, SIGTERM);
			(void)wait_exit(process);
			return;
		}
		if (round < 2)
			CHECK(WEXITSTATUS(status) != 0);
		else
			CHECK(WEXITSTATUS(status) == 0);
		CHECK(store > 0 && gone(store));
		CHECK(net > 0 && gone(net));
	}

	/* The socket a run left is replaced by the next one. */
	CHECK(stat(socket_path, &state) == 0);
}

/* Sends one LIST request and verifies that an ACCOUNTS reply comes back. */
static int
ask_list_ok(
	int descriptor,
	uint32_t request)
{
	unsigned char frame[128];
	struct acp_header header;
	long result;
	long number;
	size_t length;
	ssize_t sent;
	int status;

	/* Encodes and sends the LIST request. */
	length = make_request(frame, sizeof(frame), ACP_OP_LIST, request);
	if (length == 0U)
		return 0;
	sent = send(descriptor, frame, length, MSG_NOSIGNAL);
	if (sent != (ssize_t)length)
		return 0;

	/* Reads and validates the ACCOUNTS reply. */
	status = read_answer(descriptor, &header, &result, &number);
	if (status != 0)
		return 0;
	if (header.op != ACP_OP_ACCOUNTS || header.request != request || result != 0)
		return 0;

	/* Succeeded: the daemon answered LIST. */
	return 1;
}

/* Sends an Apple SIGN_IN request so the daemon spawns a network worker job. */
static int
send_apple_sign_in(
	int descriptor,
	uint32_t request)
{
	struct acp_writer writer;
	unsigned char frame[256];
	size_t length;
	ssize_t sent;

	/* Encodes a valid Apple sign-in request with synthetic test credentials. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SIGN_IN, request);
	acp_put_u32(&writer, ACP_TAG_SERVICE, KL_ONLINE_SERVICE_APPLE);
	acp_put_u32(&writer, ACP_TAG_USES, KL_ONLINE_USE_MAIL);
	acp_put_text(&writer, ACP_TAG_ADDRESS, "worker@example.com");
	acp_put_bytes(&writer, ACP_TAG_SECRET, "test-app-pass", 13U);
	length = acp_end(&writer);
	if (length == 0U)
		return 0;

	/* Sends the frame to trigger a worker launch. */
	sent = send(descriptor, frame, length, MSG_NOSIGNAL);
	if (sent != (ssize_t)length)
		return 0;

	/* Succeeded: the sign-in request was sent. */
	return 1;
}

/* Waits up to two seconds for net to have at least one running worker child. */
static pid_t
wait_worker(
	pid_t net)
{
	pid_t workers[8];
	unsigned count;
	int i;

	/* Polls /proc until a worker child of net appears. */
	for (i = 0; i < 200; i++) {
		count = children_of(net, workers, 8U);
		if (count >= 1U)
			return workers[0];
		sleep_milliseconds(10);
	}

	/* Reports that no worker appeared in time. */
	return -1;
}

/* Stops a tracked leftover process by PID so failed runs leave nothing behind. */
static void
cleanup_pid(
	pid_t process)
{
	/* Kills only a valid positive PID that is still running. */
	if (process <= 0)
		return;
	(void)kill(process, SIGKILL);
	(void)gone_within(process, 2000);
}

/* Waits up to milliseconds for every PID in pids to exit, recording each result in gone_out. */
static void
wait_all_gone(
	const pid_t *pids,
	int *gone_out,
	unsigned count,
	int milliseconds)
{
	int rounds;
	int round;
	int status;
	int remaining;
	pid_t parent;
	unsigned i;

	/* Marks invalid PIDs as not gone and polls all valid ones against one shared deadline. */
	for (i = 0U; i < count; i++)
		gone_out[i] = 0;

	rounds = (milliseconds + 9) / 10;
	if (rounds < 1)
		rounds = 1;

	/* Polls every remaining process every 10 ms until all have ended or time runs out. */
	for (round = 0; round < rounds; round++) {
		remaining = 0;
		for (i = 0U; i < count; i++) {
			if (gone_out[i] != 0)
				continue;
			if (pids[i] <= 0)
				continue;
			status = kill(pids[i], 0);
			if (status != 0 && errno == ESRCH) {
				gone_out[i] = 1;
				continue;
			}
			parent = parent_of(pids[i]);
			if (parent == -1) {
				gone_out[i] = 1;
				continue;
			}
			remaining = 1;
		}
		if (remaining == 0)
			return;
		sleep_milliseconds(10);
	}
}

/* Waits up to two seconds for the daemon's store and workers' parent to settle and tells them apart. */
static void
wait_children(
	pid_t daemon,
	const char *directory,
	pid_t *store,
	pid_t *net)
{
	static char links[64][256];
	int numbers[64];
	pid_t children[8];
	char users[1100];
	unsigned count;
	unsigned found;
	unsigned i;
	unsigned j;
	int round;

	/* Polls /proc until both children exist and only the store holds the users directory. */
	(void)snprintf(users, sizeof(users), "%s/users", directory);
	*store = -1;
	*net = -1;
	for (round = 0; round < 200; round++) {
		*store = -1;
		*net = -1;
		count = children_of(daemon, children, 8U);
		if (count == 2U) {
			for (i = 0U; i < count; i++) {
				found = descriptors_of(children[i], links, numbers, 64U);
				for (j = 0U; j < found; j++) {
					if (strcmp(links[j], users) == 0)
						break;
				}
				if (j < found)
					*store = children[i];
				else
					*net = children[i];
			}
			if (*store > 0 && *net > 0)
				break;
		}
		sleep_milliseconds(10);
	}
	CHECK(*store > 0 && *net > 0);
}

/* SIGKILL on the starting process ends both store and workers' parent within 5 seconds. */
static void
daemon_sigkill_basic(
	const char *daemon,
	const char *base)
{
	char sub[1024];
	char directory[1080];
	char socket_path[1080];
	char log[1080];
	pid_t pids[2];
	int vanished[2];
	pid_t process;
	pid_t store;
	pid_t net;
	int client;
	int status;

	/* Prepares a fresh directory and starts the daemon. */
	(void)snprintf(sub, sizeof(sub), "%s/1", base);
	CHECK(mkdir(sub, 0700) == 0);
	(void)snprintf(directory, sizeof(directory), "%s/db", sub);
	(void)snprintf(socket_path, sizeof(socket_path), "%s/sock", sub);
	(void)snprintf(log, sizeof(log), "%s/daemon.log", sub);
	process = start_daemon(daemon, directory, socket_path, log);
	CHECK(process > 0);
	if (process < 0)
		return;

	/* Confirms the daemon serves requests and locates both children. */
	client = connect_daemon(socket_path);
	CHECK(client >= 0);
	if (client >= 0) {
		CHECK(ask_list_ok(client, 1U));
		(void)close(client);
	}
	wait_children(process, directory, &store, &net);

	/* Sends SIGKILL to the starting process and checks both children exit within 5 seconds. */
	CHECK(kill(process, SIGKILL) == 0);
	status = wait_exit(process);
	CHECK(status >= 0 && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
	pids[0] = store;
	pids[1] = net;
	wait_all_gone(pids, vanished, 2U, 5000);
	CHECK(vanished[0]);
	CHECK(vanished[1]);

	/* Cleans up any leftover tracked processes when a check failed. */
	if (!vanished[0])
		cleanup_pid(store);
	if (!vanished[1])
		cleanup_pid(net);
}

/* SIGKILL while a worker is running ends store, workers' parent and the worker. */
static void
daemon_sigkill_worker(
	const char *daemon_sleeping,
	const char *base)
{
	char sub[1024];
	char directory[1080];
	char socket_path[1080];
	char log[1080];
	pid_t pids[3];
	int vanished[3];
	pid_t process;
	pid_t store;
	pid_t net;
	pid_t worker;
	int client;
	int status;

	/* Prepares a fresh directory and starts the sleeping-worker daemon. */
	(void)snprintf(sub, sizeof(sub), "%s/2", base);
	CHECK(mkdir(sub, 0700) == 0);
	(void)snprintf(directory, sizeof(directory), "%s/db", sub);
	(void)snprintf(socket_path, sizeof(socket_path), "%s/sock", sub);
	(void)snprintf(log, sizeof(log), "%s/daemon.log", sub);
	process = start_daemon(daemon_sleeping, directory, socket_path, log);
	CHECK(process > 0);
	if (process < 0)
		return;

	/* Waits until the daemon serves requests, locates both children and launches a worker job. */
	client = connect_daemon(socket_path);
	CHECK(client >= 0);
	if (client >= 0)
		CHECK(ask_list_ok(client, 19U));
	wait_children(process, directory, &store, &net);
	worker = -1;
	if (client >= 0) {
		CHECK(send_apple_sign_in(client, 20U));
		if (net > 0)
			worker = wait_worker(net);
	}
	CHECK(worker > 0);

	/* Sends SIGKILL to the starting process and verifies store, net and worker all end. */
	CHECK(kill(process, SIGKILL) == 0);
	status = wait_exit(process);
	CHECK(status >= 0 && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
	pids[0] = store;
	pids[1] = net;
	pids[2] = worker;
	wait_all_gone(pids, vanished, 3U, 5000);
	CHECK(vanished[0]);
	CHECK(vanished[1]);
	CHECK(vanished[2]);

	/* Cleans up any leftover tracked processes when a check failed. */
	if (!vanished[2])
		cleanup_pid(worker);
	if (!vanished[1])
		cleanup_pid(net);
	if (!vanished[0])
		cleanup_pid(store);
	if (client >= 0)
		(void)close(client);
}

/* SIGKILL followed by restart in the same directory leaves no old processes and serves clients. */
static void
daemon_sigkill_restart(
	const char *daemon,
	const char *base)
{
	char sub[1024];
	char directory[1080];
	char socket_path[1080];
	char log[1080];
	unsigned char frame[256];
	struct acp_header header;
	long result;
	long number;
	size_t length;
	pid_t old_pids[2];
	int old_vanished[2];
	pid_t new_pids[2];
	int new_vanished[2];
	pid_t first_process;
	pid_t old_store;
	pid_t old_net;
	pid_t second_process;
	pid_t new_store;
	pid_t new_net;
	int client;
	int status;

	/* Starts the first daemon and saves a named secret so user state is loaded. */
	(void)snprintf(sub, sizeof(sub), "%s/3", base);
	CHECK(mkdir(sub, 0700) == 0);
	(void)snprintf(directory, sizeof(directory), "%s/db", sub);
	(void)snprintf(socket_path, sizeof(socket_path), "%s/sock", sub);
	(void)snprintf(log, sizeof(log), "%s/daemon.log", sub);
	first_process = start_daemon(daemon, directory, socket_path, log);
	CHECK(first_process > 0);
	if (first_process < 0)
		return;
	client = connect_daemon(socket_path);
	CHECK(client >= 0);
	if (client >= 0) {
		length = make_request(frame, sizeof(frame), ACP_OP_SECRET_SAVE, 30U);
		CHECK(length != 0U && send(client, frame, length, MSG_NOSIGNAL) == (ssize_t)length);
		CHECK(read_answer(client, &header, &result, &number) == 0 && header.op == ACP_OP_END && number == 0);
		(void)close(client);
	}
	wait_children(first_process, directory, &old_store, &old_net);

	/* Sends SIGKILL to the first starting process and immediately restarts in the same directory. */
	CHECK(kill(first_process, SIGKILL) == 0);
	status = wait_exit(first_process);
	CHECK(status >= 0 && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

	second_process = start_daemon(daemon, directory, socket_path, log);
	CHECK(second_process > 0);
	new_store = -1;
	new_net = -1;
	if (second_process > 0) {
		/*
		 * Waits for both children of the restarted daemon before connecting,
		 * which guarantees the new daemon has already replaced socket_path.
		 */
		wait_children(second_process, directory, &new_store, &new_net);
		CHECK(new_store != old_store && new_net != old_net);
	}

	/* Verifies the old processes are gone within 5 seconds and the new daemon answers. */
	old_pids[0] = old_store;
	old_pids[1] = old_net;
	wait_all_gone(old_pids, old_vanished, 2U, 5000);
	CHECK(old_vanished[0]);
	CHECK(old_vanished[1]);
	if (second_process > 0) {
		client = connect_daemon(socket_path);
		CHECK(client >= 0);
		if (client >= 0) {
			CHECK(ask_list_ok(client, 31U));
			length = make_request(frame, sizeof(frame), ACP_OP_SECRET_LOAD, 32U);
			CHECK(length != 0U && send(client, frame, length, MSG_NOSIGNAL) == (ssize_t)length);
			CHECK(read_answer(client, &header, &result, &number) == 0 && header.op == ACP_OP_SECRET && number == 0);
			(void)close(client);
		}
		CHECK(kill(second_process, SIGTERM) == 0);
		status = wait_exit(second_process);
		CHECK(status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
		if (status < 0)
			cleanup_pid(second_process);
		new_pids[0] = new_store;
		new_pids[1] = new_net;
		wait_all_gone(new_pids, new_vanished, 2U, 5000);
		CHECK(new_vanished[0]);
		CHECK(new_vanished[1]);
		if (!new_vanished[0])
			cleanup_pid(new_store);
		if (!new_vanished[1])
			cleanup_pid(new_net);
	}

	/* Cleans up any leftover old processes when a check failed. */
	if (!old_vanished[0])
		cleanup_pid(old_store);
	if (!old_vanished[1])
		cleanup_pid(old_net);
}

/* A client left connected during SIGKILL sees EOF within 5 seconds. */
static void
daemon_sigkill_client(
	const char *daemon,
	const char *base)
{
	char sub[1024];
	char directory[1080];
	char socket_path[1080];
	char log[1080];
	pid_t pids[2];
	int vanished[2];
	pid_t process;
	pid_t store;
	pid_t net;
	int client;
	int status;
	int client_ended;

	/* Starts the daemon and establishes a live client connection. */
	(void)snprintf(sub, sizeof(sub), "%s/4", base);
	CHECK(mkdir(sub, 0700) == 0);
	(void)snprintf(directory, sizeof(directory), "%s/db", sub);
	(void)snprintf(socket_path, sizeof(socket_path), "%s/sock", sub);
	(void)snprintf(log, sizeof(log), "%s/daemon.log", sub);
	process = start_daemon(daemon, directory, socket_path, log);
	CHECK(process > 0);
	if (process < 0)
		return;
	client = connect_daemon(socket_path);
	CHECK(client >= 0);
	if (client >= 0)
		CHECK(ask_list_ok(client, 40U));
	wait_children(process, directory, &store, &net);

	/* Sends SIGKILL to the starting process while the client stays connected. */
	CHECK(kill(process, SIGKILL) == 0);
	status = wait_exit(process);
	CHECK(status >= 0 && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
	client_ended = 0;
	if (client >= 0)
		client_ended = ends_within(client, 5000);
	CHECK(client_ended);
	pids[0] = store;
	pids[1] = net;
	wait_all_gone(pids, vanished, 2U, 5000);
	CHECK(vanished[0]);
	CHECK(vanished[1]);

	/* Cleans up any leftover tracked processes and closes the client socket. */
	if (!vanished[0])
		cleanup_pid(store);
	if (!vanished[1])
		cleanup_pid(net);
	if (client >= 0)
		(void)close(client);
}

/* Runs the four starting-process SIGKILL scenarios. */
static void
daemon_sigkill(
	const char *daemon,
	const char *daemon_sleeping,
	const char *base)
{
	/* Creates the parent directory for the four SIGKILL sub-runs. */
	CHECK(mkdir(base, 0700) == 0);
	daemon_sigkill_basic(daemon, base);
	daemon_sigkill_worker(daemon_sleeping, base);
	daemon_sigkill_restart(daemon, base);
	daemon_sigkill_client(daemon, base);
}
#endif

/* Runs one scenario. */
int
main(
	int argc,
	char **argv)
{
	(void)signal(SIGPIPE, SIG_IGN);
	if (argc < 2)
		return 2;
#ifndef SLEEPING_WORKER
	if (strcmp(argv[1], "ids") == 0) {
		ids_rule();
	} else if (strcmp(argv[1], "job") == 0) {
		job_result();
	} else if (strcmp(argv[1], "daemon") == 0 && argc == 4) {
		daemon_life(argv[2], argv[3]);
	} else if (strcmp(argv[1], "sigkill") == 0 && argc == 5) {
		daemon_sigkill(argv[2], argv[3], argv[4]);
	} else {
		return 2;
	}
#else
	if (strcmp(argv[1], "limits") != 0)
		return 2;
	job_limits();
	store_gone();
	parent_gone();
#endif
	printf("%s: %u failures\n", argv[1], failures);
	return failures == 0 ? 0 : 1;
}
