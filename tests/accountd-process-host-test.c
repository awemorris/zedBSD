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
/* Whether the descriptors of a process are exactly 0 to 2. */
static int
standard_alone(
	pid_t process)
{
	static char links[64][256];
	int numbers[64];
	unsigned count;
	unsigned i;

	count = descriptors_of(process, links, numbers, 64U);
	if (count != 3U)
		return 0;
	for (i = 0; i < count; i++) {
		if (numbers[i] > 2)
			return 0;
	}
	return 1;
}

#endif

/* Whether a process is gone, waiting up to two seconds. */
static int
gone(
	pid_t process)
{
	int i;
	int status;

	for (i = 0; i < 200; i++) {
		status = kill(process, 0);
		if (status != 0 && errno == ESRCH)
			return 1;
		if (parent_of(process) == -1)
			return 1;
		sleep_milliseconds(10);
	}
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
		{ ACP_OP_SIGN_IN, ACP_OP_END, 6, -1 },
		{ ACP_OP_SET_USES, ACP_OP_END, 6, -1 },
		{ ACP_OP_REMOVE, ACP_OP_END, 6, -1 },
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

/* Sends an unimplemented JOB_SIGN_IN request to a worker socket. */
static void
send_unimplemented_job(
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

/* One job through the parent: its worker answers "failed" and the socket ends. */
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
	send_unimplemented_job(job, 3U);
	CHECK(read_answer(job, &header, &result, &number) == 0);
	CHECK(header.op == ACP_OP_JOB_RESULT && result == 6 && number == -1);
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
	send_unimplemented_job(job, 4U);
	CHECK(read_answer(job, &header, &result, &number) == 0 && result == 6);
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
		ac_net_run_with_store(kept[0], kept[1]);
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
		CHECK(standard_alone(process));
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
	} else {
		return 2;
	}
#else
	if (strcmp(argv[1], "limits") != 0)
		return 2;
	job_limits();
	store_gone();
#endif
	printf("%s: %u failures\n", argv[1], failures);
	return failures == 0 ? 0 : 1;
}
