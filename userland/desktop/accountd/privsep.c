/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's process separation (privsep.h).
 *
 * The parent of the workers looks at four things: the store's channel, where
 * jobs come; a pipe of its own, which its signal handler writes when a worker
 * ended or the parent itself was told to end; the read end of the pipe whose
 * only write end the store holds, which ends when the store does; and the read
 * end of the pipe whose only write end the starting process holds, which ends
 * when the starting process does.  It reads no secret: a job's content goes
 * over the job's socket between the store and the worker.  When it ends, it
 * kills the workers that are left.
 */

#include "privsep.h"
#include "worker.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

/* The most descriptors one process keeps besides the standard three. */
#define AC_KEEP_MAX		8U

/* The bytes of a job's datagram: the serial and the time limit. */
#define AC_JOB_MESSAGE		8U

/* The room for the descriptors a datagram brings, more than the one it may bring. */
#define AC_JOB_DESCRIPTORS	8U

/*
 * One worker the parent waits for.  A slot with process 0 is free; killed
 * tells that the worker was sent SIGKILL and only its end is awaited.
 */
struct ac_job_child { pid_t process; int64_t deadline; int killed; };

/*
 * The write end of the pipe the signal handler of the parent of the workers
 * wakes its loop through.  It is set before the handler is installed and
 * stays until the process ends.
 */
static int net_wake = -1;

/*
 * Set by the signal handler when the parent of the workers is told to end by
 * SIGTERM or SIGINT, and read by its loop.
 */
static volatile sig_atomic_t net_ending;

static int choose_user(const char *name, long number, uid_t *uid);
static int choose_group(const char *name, long number, gid_t *gid);
static void keep_descriptors(int *descriptors, unsigned count, int quiet);
static void put_le32(unsigned char *bytes, uint32_t value);
static uint32_t get_le32(const unsigned char *bytes);
static int64_t clock_milliseconds(void);
static void net_signal(int number);
static void net_block(int how);
static void net_reap(struct ac_job_child *children);
static int net_expire(struct ac_job_child *children);
static int net_accept(int channel, struct ac_job_child *children);
static void net_worker(int job);
static void net_start(struct ac_job_child *children, uint32_t serial, uint32_t seconds, int job);
static void net_end_children(struct ac_job_child *children);

/*
 * Chooses the users and groups of the two separated processes.
 *
 * A daemon not started by root keeps its own user.  Otherwise the numbers of
 * the accounts' names are used, or, on a system whose account files have no
 * such name, the fixed numbers, unless another user or group has one.
 */
int
ac_ids_choose(
	struct ac_ids *ids)
{
	uid_t uid;
	int error;

	/* A daemon that is not root changes nothing. */
	uid = geteuid();
	if (uid != 0) {
		ids->drop = 0;
		ids->store_uid = uid;
		ids->net_uid = uid;
		ids->store_gid = getegid();
		ids->net_gid = ids->store_gid;
		return 0;
	}

	/* The store's user and group. */
	ids->drop = 1;
	error = choose_user(AC_STORE_USER, AC_STORE_ID, &ids->store_uid);
	if (error != 0)
		return error;
	error = choose_group(AC_STORE_USER, AC_STORE_ID, &ids->store_gid);
	if (error != 0)
		return error;

	/* The network processes' user and group. */
	error = choose_user(AC_NET_USER, AC_NET_ID, &ids->net_uid);
	if (error != 0)
		return error;
	error = choose_group(AC_NET_USER, AC_NET_ID, &ids->net_gid);
	if (error != 0)
		return error;

	/* Succeeded: the four numbers are chosen. */
	return 0;
}

/*
 * Picks the number of a user or a group.
 *
 * The number the name has is used; a name that is not there gets the fixed
 * number when no other name has it, and otherwise the answer is EEXIST.
 */
int
ac_ids_pick(
	long number,
	long by_name,
	const char *holder,
	const char *name,
	long *chosen)
{
	int differs;

	/* The name's own number comes first. */
	if (by_name >= 0) {
		*chosen = by_name;
		return 0;
	}

	/* The fixed number, unless it is somebody else's. */
	if (holder != NULL) {
		differs = strcmp(holder, name);
		if (differs != 0)
			return EEXIST;
	}
	*chosen = number;

	/* Succeeded: the fixed number is free. */
	return 0;
}

/*
 * Changes this process to a user and a group for good.
 *
 * The process ends when it cannot, or when root can be had again.
 */
void
ac_drop(
	uid_t uid,
	gid_t gid)
{
	int status;

	/* No supplementary group, then the group, then the user. */
	status = setgroups(0U, NULL);
	if (status == 0)
		status = setgid(gid);
	if (status == 0)
		status = setuid(uid);
	if (status != 0) {
		syslog(LOG_ERR, "could not change to user %lu: %m", (unsigned long)uid);
		_exit(1);
	}

	/* A change that can be undone is no change. */
	status = setuid(0);
	if (status == 0)
		abort();
}

/*
 * Keeps only some descriptors, moved to 3, 4, and so on, with 0 to 2 on
 * /dev/null.
 *
 * The array holds the new numbers afterwards.  The log's connection is
 * closed with the rest, so the caller closes the log before.  The process
 * ends when it cannot.
 */
void
ac_keep_only(
	int *descriptors,
	unsigned count)
{
	/* The standard three go to /dev/null. */
	keep_descriptors(descriptors, count, 1);
}

/*
 * Keeps only some descriptors, moved to 3, 4, and so on, and the standard
 * three.
 *
 * A daemon run in the foreground with its log on standard error keeps them.
 */
void
ac_keep_with_standard(
	int *descriptors,
	unsigned count)
{
	/* The standard three stay as they are. */
	keep_descriptors(descriptors, count, 0);
}

/*
 * Asks the parent of the workers for one worker on a job's socket.
 *
 * The caller keeps its own copy of the socket and closes it.  Returns 0 or an
 * errno value; a channel that has no room gives EAGAIN rather than waiting.
 */
int
ac_job_send(
	int channel,
	uint32_t serial,
	uint32_t seconds,
	int job)
{
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	unsigned char bytes[AC_JOB_MESSAGE];
	struct cmsghdr *message_control;
	struct msghdr message;
	struct iovec vector;
	ssize_t sent;

	/* The serial and the limit. */
	put_le32(bytes, serial);
	put_le32(bytes + 4, seconds);
	memset(&message, 0, sizeof(message));
	vector.iov_base = bytes;
	vector.iov_len = sizeof(bytes);
	message.msg_iov = &vector;
	message.msg_iovlen = 1;

	/* The job's socket. */
	memset(&control, 0, sizeof(control));
	message.msg_control = control.space;
	message.msg_controllen = sizeof(control.space);
	message_control = CMSG_FIRSTHDR(&message);
	message_control->cmsg_level = SOL_SOCKET;
	message_control->cmsg_type = SCM_RIGHTS;
	message_control->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(message_control), &job, sizeof(int));

	/* One datagram, without waiting. */
	sent = sendmsg(channel, &message, MSG_DONTWAIT | MSG_NOSIGNAL);
	if (sent < 0)
		return errno;
	if (sent != (ssize_t)sizeof(bytes))
		return EIO;

	/* Succeeded: the parent has the job. */
	return 0;
}

/*
 * Runs the parent of the workers until the channel ends or it is told to
 * end, and then kills the workers that are left.
 */
void
ac_net_run(
	int channel)
{
	/* No pipe of a store or starting process to watch. */
	ac_net_run_with_store(channel, -1, -1);
}

/*
 * Runs the parent of the workers until the channel ends, the store's pipe
 * ends, the starting process's pipe ends or it is told to end, and then kills
 * the workers that are left.
 */
void
ac_net_run_with_store(
	int channel,
	int life,
	int parent_life)
{
	static const int signals[] = { SIGCHLD, SIGTERM, SIGINT };
	struct ac_job_child children[AC_JOBS_MAX];
	struct sigaction action;
	struct pollfd watched[4];
	char drained[64];
	ssize_t got;
	int wake[2];
	int timeout;
	int status;
	int ended;
	size_t i;

	/* Keeps the inherited channel closed across exec. */
	(void)fcntl(channel, F_SETFD, FD_CLOEXEC);

	/* Keeps the store life pipe non-blocking and closed across exec when present. */
	if (life >= 0) {
		(void)fcntl(life, F_SETFL, O_NONBLOCK);
		(void)fcntl(life, F_SETFD, FD_CLOEXEC);
	}

	/* Keeps the starting process life pipe non-blocking and closed across exec when present. */
	if (parent_life >= 0) {
		(void)fcntl(parent_life, F_SETFL, O_NONBLOCK);
		(void)fcntl(parent_life, F_SETFD, FD_CLOEXEC);
	}

	/* The pipe the signal handler writes, not blocking at either end. */
	status = pipe(wake);
	if (status != 0) {
		syslog(LOG_ERR, "no pipe for the workers' parent: %m");
		return;
	}
	for (i = 0; i < 2U; i++) {
		(void)fcntl(wake[i], F_SETFL, O_NONBLOCK);
		(void)fcntl(wake[i], F_SETFD, FD_CLOEXEC);
	}
	net_wake = wake[1];

	/* The handler of the three signals. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = net_signal;
	(void)sigemptyset(&action.sa_mask);
	for (i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
		(void)sigaction(signals[i], &action, NULL);
	net_block(SIG_UNBLOCK);

	/* One round for each event. */
	memset(children, 0, sizeof(children));
	for (;;) {
		/* Told to end. */
		if (net_ending)
			break;

		/* Forgets the workers that ended, and kills those past their limit. */
		net_reap(children);
		timeout = net_expire(children);

		/* Waits for a job, a signal, the store's or starting process's end, or the next limit. */
		watched[0].fd = channel;
		watched[0].events = POLLIN;
		watched[0].revents = 0;
		watched[1].fd = wake[0];
		watched[1].events = POLLIN;
		watched[1].revents = 0;
		watched[2].fd = life;
		watched[2].events = POLLIN;
		watched[2].revents = 0;
		watched[3].fd = parent_life;
		watched[3].events = POLLIN;
		watched[3].revents = 0;
		status = poll(watched, 4U, timeout);
		if (status < 0) {
			if (errno == EINTR)
				continue;
			syslog(LOG_ERR, "the workers' parent could not wait: %m");
			break;
		}

		/* Empties the pipe; its bytes only wake the loop. */
		if (watched[1].revents != 0) {
			for (;;) {
				got = read(wake[0], drained, sizeof(drained));
				if (got <= 0)
					break;
			}
		}

		/* Ends at once if told to end by signal before reporting a peer EOF. */
		if (net_ending)
			break;

		/* The starting process is gone: nothing is ever written to its pipe. */
		if (watched[3].revents != 0) {
			got = read(parent_life, drained, sizeof(drained));
			if (got == 0 ||
			    (got < 0 &&
			     errno != EAGAIN &&
			     errno != EWOULDBLOCK &&
			     errno != EINTR)) {
				syslog(LOG_ERR, "the starting process ended: workers' parent ending");
				break;
			}
		}

		/* The store is gone: nothing is ever written to its pipe. */
		if (watched[2].revents != 0) {
			got = read(life, drained, sizeof(drained));
			if (got == 0 ||
			    (got < 0 &&
			     errno != EAGAIN &&
			     errno != EWOULDBLOCK &&
			     errno != EINTR)) {
				syslog(LOG_ERR, "the store ended: workers' parent ending");
				break;
			}
		}

		/* Takes a job, or learns that the store went. */
		if (watched[0].revents != 0) {
			ended = net_accept(channel, children);
			if (ended)
				break;
		}
	}

	/* No worker stays behind. */
	net_end_children(children);
	(void)close(wake[0]);
	(void)close(wake[1]);
	net_wake = -1;
}

/* Chooses one user's number, saying why it cannot be. */
static int
choose_user(
	const char *name,
	long number,
	uid_t *uid)
{
	struct passwd *account;
	char holder[65];
	const char *other;
	long by_name;
	long chosen;
	int error;

	/* The number the name has. */
	by_name = -1;
	account = getpwnam(name);
	if (account != NULL)
		by_name = (long)account->pw_uid;

	/* The name that has the fixed number. */
	other = NULL;
	account = getpwuid((uid_t)number);
	if (account != NULL) {
		(void)snprintf(holder, sizeof(holder), "%s", account->pw_name);
		other = holder;
	}

	/* The rule. */
	error = ac_ids_pick(number, by_name, other, name, &chosen);
	if (error != 0) {
		syslog(LOG_ERR, "user ID %ld is another user's (%s): not starting", number, holder);
		return error;
	}
	if (by_name < 0)
		syslog(LOG_NOTICE, "no user %s in /etc/passwd: using %ld", name, number);
	*uid = (uid_t)chosen;

	/* Succeeded. */
	return 0;
}

/* Chooses one group's number, saying why it cannot be. */
static int
choose_group(
	const char *name,
	long number,
	gid_t *gid)
{
	struct group *group;
	char holder[65];
	const char *other;
	long by_name;
	long chosen;
	int error;

	/* The number the name has. */
	by_name = -1;
	group = getgrnam(name);
	if (group != NULL)
		by_name = (long)group->gr_gid;

	/* The name that has the fixed number. */
	other = NULL;
	group = getgrgid((gid_t)number);
	if (group != NULL) {
		(void)snprintf(holder, sizeof(holder), "%s", group->gr_name);
		other = holder;
	}

	/* The rule. */
	error = ac_ids_pick(number, by_name, other, name, &chosen);
	if (error != 0) {
		syslog(LOG_ERR, "group ID %ld is another group's (%s): not starting", number, holder);
		return error;
	}
	if (by_name < 0)
		syslog(LOG_NOTICE, "no group %s in /etc/group: using %ld", name, number);
	*gid = (gid_t)chosen;

	/* Succeeded. */
	return 0;
}

/* Moves the descriptors to 3, 4, ..., closes the others, and with quiet puts 0 to 2 on /dev/null. */
static void
keep_descriptors(
	int *descriptors,
	unsigned count,
	int quiet)
{
	int copies[AC_KEEP_MAX];
	int devnull;
	int status;
	unsigned i;

	/* No more than the room. */
	if (count > AC_KEEP_MAX)
		_exit(1);

	/* Copies above the places they go to, so that none is overwritten while moving. */
	for (i = 0; i < count; i++) {
		copies[i] = fcntl(descriptors[i], F_DUPFD_CLOEXEC, (int)(3U + count));
		if (copies[i] < 0)
			_exit(1);
	}

	/* The standard three on /dev/null. */
	if (quiet) {
		devnull = open("/dev/null", O_RDWR);
		if (devnull < 0)
			_exit(1);
		for (i = 0; i < 3U; i++) {
			status = dup2(devnull, (int)i);
			if (status < 0)
				_exit(1);
		}
		if (devnull > 2)
			(void)close(devnull);
	}

	/* The kept ones in their places. */
	for (i = 0; i < count; i++) {
		status = dup2(copies[i], (int)(3U + i));
		if (status < 0)
			_exit(1);
		descriptors[i] = (int)(3U + i);
	}

	/* Everything above them goes. */
	(void)closefrom((int)(3U + count));
}

/* Writes a number as four bytes, the low one first. */
static void
put_le32(
	unsigned char *bytes,
	uint32_t value)
{
	unsigned i;

	/* One byte at a time. */
	for (i = 0; i < 4U; i++)
		bytes[i] = (unsigned char)(value >> (8U * i));
}

/* Reads four bytes, the low one first, as a number. */
static uint32_t
get_le32(
	const unsigned char *bytes)
{
	uint32_t value;
	unsigned i;

	/* One byte at a time. */
	value = 0;
	for (i = 0; i < 4U; i++)
		value |= (uint32_t)bytes[i] << (8U * i);

	/* Succeeded: the number. */
	return value;
}

/* The monotonic clock in milliseconds. */
static int64_t
clock_milliseconds(
	void)
{
	struct timespec now;
	int status;

	/* A clock that fails gives the start of time, so that limits run out. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Succeeded: the time. */
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Notes a signal of the workers' parent and wakes its loop. */
static void
net_signal(
	int number)
{
	ssize_t sent;
	int saved;

	/* Keeps errno for the interrupted code. */
	saved = errno;
	if (number != SIGCHLD)
		net_ending = 1;
	sent = write(net_wake, "", 1);
	(void)sent;		/* A full pipe wakes the loop all the same. */
	errno = saved;
}

/* Blocks or unblocks the three signals of the workers' parent. */
static void
net_block(
	int how)
{
	sigset_t set;

	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGCHLD);
	(void)sigaddset(&set, SIGTERM);
	(void)sigaddset(&set, SIGINT);
	(void)sigprocmask(how, &set, NULL);
}

/* Frees the slots of the workers that ended. */
static void
net_reap(
	struct ac_job_child *children)
{
	pid_t ended;
	int status;
	unsigned i;

	/* One ended worker each round, until none is left to wait for. */
	for (;;) {
		ended = waitpid(-1, &status, WNOHANG);
		if (ended <= 0)
			break;

		/* The slot of the worker that ended. */
		for (i = 0; i < AC_JOBS_MAX; i++) {
			if (children[i].process == ended)
				children[i].process = 0;
		}
	}
}

/* Kills the workers past their limit, and gives the milliseconds to the next limit, or -1. */
static int
net_expire(
	struct ac_job_child *children)
{
	int64_t now;
	int64_t next;
	int64_t left;
	unsigned i;

	/* The earliest limit of the workers still running. */
	now = clock_milliseconds();
	next = -1;
	for (i = 0; i < AC_JOBS_MAX; i++) {
		if (children[i].process == 0 || children[i].killed)
			continue;
		if (children[i].deadline <= now) {
			(void)kill(children[i].process, SIGKILL);
			children[i].killed = 1;
			continue;
		}
		left = children[i].deadline - now;
		if (next < 0 || left < next)
			next = left;
	}

	/* A wait longer than poll can take is cut; the loop comes back. */
	if (next > 3600000)
		next = 3600000;
	return (int)next;
}

/* Takes one datagram of the channel; returns 1 when the channel ended. */
static int
net_accept(
	int channel,
	struct ac_job_child *children)
{
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(AC_JOB_DESCRIPTORS * sizeof(int))];
	} control;
	unsigned char bytes[AC_JOB_MESSAGE + 1U];
	struct cmsghdr *message_control;
	struct msghdr message;
	struct iovec vector;
	int descriptors[AC_JOB_DESCRIPTORS];
	uint32_t serial;
	uint32_t seconds;
	ssize_t length;
	size_t carried;
	size_t count;
	size_t i;

	/* The datagram, with room for one byte too many to tell it apart. */
	memset(&message, 0, sizeof(message));
	memset(&control, 0, sizeof(control));
	vector.iov_base = bytes;
	vector.iov_len = sizeof(bytes);
	message.msg_iov = &vector;
	message.msg_iovlen = 1;
	message.msg_control = control.space;
	message.msg_controllen = sizeof(control.space);
	length = recvmsg(channel, &message, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
	if (length < 0) {
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
			return 0;
		return 1;
	}

	/* The descriptors it brought. */
	count = 0;
	for (message_control = CMSG_FIRSTHDR(&message); message_control != NULL; message_control = CMSG_NXTHDR(&message, message_control)) {
		if (message_control->cmsg_level != SOL_SOCKET || message_control->cmsg_type != SCM_RIGHTS)
			continue;
		carried = (message_control->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		for (i = 0; i < carried && count < AC_JOB_DESCRIPTORS; i++) {
			memcpy(&descriptors[count], CMSG_DATA(message_control) + i * sizeof(int), sizeof(int));
			count++;
		}
	}

	/* Nothing at all is the end of the channel. */
	if (length == 0 && count == 0)
		return 1;

	/* Anything but 8 bytes and one socket is dropped. */
	if (length != (ssize_t)AC_JOB_MESSAGE ||
	    count != 1U ||
	    (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0) {
		for (i = 0; i < count; i++)
			(void)close(descriptors[i]);
		return 0;
	}

	/* One job. */
	serial = get_le32(bytes);
	seconds = get_le32(bytes + 4);
	net_start(children, serial, seconds, descriptors[0]);

	/* Succeeded: the channel is still there. */
	return 0;
}

/* Forks a worker for one job, or closes the job's socket when there is no room. */
static void
net_start(
	struct ac_job_child *children,
	uint32_t serial,
	uint32_t seconds,
	int job)
{
	struct ac_job_child *slot;
	pid_t child;
	unsigned i;

	/* A free slot, after forgetting the workers that just ended. */
	net_reap(children);
	slot = NULL;
	for (i = 0; i < AC_JOBS_MAX; i++) {
		if (children[i].process == 0) {
			slot = &children[i];
			break;
		}
	}

	/* The store sees the end of the socket. */
	if (slot == NULL) {
		syslog(LOG_WARNING, "job %lu refused: %u workers run already", (unsigned long)serial, AC_JOBS_MAX);
		(void)close(job);
		return;
	}

	/* The signals wait while a worker is being made, which resets their handlers first. */
	net_block(SIG_BLOCK);

	child = fork();
	if (child == 0)
		net_worker(job);
	if (child < 0) {
		syslog(LOG_ERR, "no worker for job %lu: %m", (unsigned long)serial);
	} else {
		slot->process = child;
		slot->killed = 0;
		slot->deadline = clock_milliseconds() + (int64_t)seconds * 1000;
	}

	net_block(SIG_UNBLOCK);

	/* The worker holds its own copy. */
	(void)close(job);
}

/* The worker: keeps the job's socket alone and does the job; does not return. */
static void
net_worker(
	int job)
{
	sigset_t none;
	int status;

	/* The log's connection goes with the other descriptors. */
	closelog();

	/* The parent's handlers are not the worker's. */
	(void)signal(SIGCHLD, SIG_DFL);
	(void)signal(SIGTERM, SIG_DFL);
	(void)signal(SIGINT, SIG_DFL);
	(void)sigemptyset(&none);
	(void)sigprocmask(SIG_SETMASK, &none, NULL);

	/* The channel and the pipe are closed with everything else. */
	ac_keep_only(&job, 1U);

	status = ac_worker_run(job);
	_exit(status);
}

/* Kills the workers that are left and waits for them. */
static void
net_end_children(
	struct ac_job_child *children)
{
	pid_t ended;
	int status;
	unsigned i;

	/* All at once. */
	for (i = 0; i < AC_JOBS_MAX; i++) {
		if (children[i].process != 0)
			(void)kill(children[i].process, SIGKILL);
	}

	/* Then each end. */
	for (i = 0; i < AC_JOBS_MAX; i++) {
		if (children[i].process == 0)
			continue;
		do {
			ended = waitpid(children[i].process, &status, 0);
		} while (ended < 0 && errno == EINTR);
		children[i].process = 0;
	}
}
