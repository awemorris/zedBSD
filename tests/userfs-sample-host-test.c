/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the example daemon userfs-sample: its own main() runs in a
 * child, on a small stand-in for libuserfs that takes requests from a socket.
 * The test plays the kernel, which goes on using the node numbers of a daemon
 * that died with the daemon that takes the mount over.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/libuserfs/userfs.h"

/* What the test asks for beside the kinds of the kernel: bytes put into the open local file. */
#define WRITE_LOCAL		1000U

/* The files made to fill the numbers of a daemon. */
#define FILE_COUNT		10U

#define CHECK_EQ(a, b)		check_eq((uint64_t)(a), (uint64_t)(b), #a " == " #b, __LINE__)

/* One request, as the socket carries it. */
struct ask {
	uint32_t kind;
	uint32_t flags;
	uint64_t node;
	uint64_t node2;
	char name[64];
	char name2[64];
};

/* Its answer. */
struct told {
	int error;
	struct userfs_attr attr;
};

/* The library's types, which the daemon does not look into. */
struct userfs_session {
	const struct userfs_operations *operations;
	void *context;
};

struct userfs_call {
	int unused;
};

struct userfs_list {
	int unused;
};

/* A node number a daemon gave, as the kernel's inode of it. */
struct known {
	uint64_t node;
	uint32_t type;
	char name[64];
};

int sample_main(int argc, char **argv);

static unsigned test_checks;
static unsigned test_failures;

static struct userfs_session the_session;
static int daemon_socket = -1;		/* in the daemon: requests come and answers go here */
static int daemon_local = -1;		/* in the daemon: the local file it gave */

static int test_socket = -1;		/* in the test: the other end */
static pid_t daemon_pid;
static char work[PATH_MAX];

static struct known known[64];
static unsigned known_count;

static void
check_eq(
	uint64_t got,
	uint64_t want,
	const char *expr,
	int line)
{
	test_checks++;
	if (got != want) {
		test_failures++;
		printf("FAIL userfs-sample-host-test.c:%d: %s (got %llu, want %llu)\n", line, expr,
		    (unsigned long long)got, (unsigned long long)want);
	}
}

static void
give_up(
	const char *why)
{
	printf("FAIL: %s: %s\n", why, strerror(errno));
	exit(1);
}

/* The stand-in for the library, which runs in the daemon. */

int
userfs_session_open(
	const struct userfs_options *options,
	const struct userfs_operations *operations,
	void *context,
	struct userfs_session **result)
{
	(void)options;
	the_session.operations = operations;
	the_session.context = context;
	*result = &the_session;
	return 0;
}

int
userfs_session_descriptor(
	const struct userfs_session *session)
{
	(void)session;
	return daemon_socket;
}

void
userfs_session_close(
	struct userfs_session *session)
{
	(void)session;
	(void)close(daemon_socket);
}

static int
tell(
	int error,
	const struct userfs_attr *attr)
{
	struct told told;

	memset(&told, 0, sizeof(told));
	told.error = error;
	if (attr != NULL)
		told.attr = *attr;
	return send(daemon_socket, &told, sizeof(told), 0) == (ssize_t)sizeof(told) ? 0 : EIO;
}

/* The size and times of the local file, which the kernel gives with a RELEASE. */
static void
local_attr(
	struct userfs_attr *attr)
{
	struct stat status;

	memset(attr, 0, sizeof(*attr));
	if (fstat(daemon_local, &status) != 0)
		return;
	attr->size = (uint64_t)status.st_size;
	attr->mtime = (int64_t)status.st_mtim.tv_sec;
	attr->mtime_nsec = (uint32_t)status.st_mtim.tv_nsec;
	attr->ctime = (int64_t)status.st_ctim.tv_sec;
	attr->ctime_nsec = (uint32_t)status.st_ctim.tv_nsec;
}

int
userfs_session_serve(
	struct userfs_session *session)
{
	static struct userfs_call call;
	const struct userfs_operations *operations;
	struct userfs_attr attr;
	struct ask ask;
	void *context;
	ssize_t got;
	int error;

	got = recv(daemon_socket, &ask, sizeof(ask), 0);
	if (got < 0)
		return errno;
	if (got != (ssize_t)sizeof(ask))
		return ENODEV;

	operations = session->operations;
	context = session->context;
	error = 0;
	switch (ask.kind) {
	case USERFS_LOOKUP:
		error = operations->lookup(context, &call, ask.node, ask.name);
		break;
	case USERFS_GETATTR:
		error = operations->getattr(context, &call, ask.node);
		break;
	case USERFS_OPENDIR:
		error = operations->opendir(context, &call, ask.node);
		break;
	case USERFS_CREATE:
		error = operations->create(context, &call, ask.node, ask.name, 0644U);
		break;
	case USERFS_MKDIR:
		error = operations->mkdir(context, &call, ask.node, ask.name, 0755U);
		break;
	case USERFS_UNLINK:
		error = operations->unlink(context, &call, ask.node, ask.name);
		break;
	case USERFS_RENAME:
		error = operations->rename(context, &call, ask.node, ask.name, ask.node2, ask.name2, 0U);
		break;
	case USERFS_OPEN:
		error = operations->open(context, &call, ask.node, 7U, ask.flags);
		break;
	case USERFS_MODIFY:
		error = operations->modify(context, &call, ask.node, 7U);
		break;
	case WRITE_LOCAL:
		if (pwrite(daemon_local, ask.name, strlen(ask.name), 0) < 0)
			error = errno;
		local_attr(&attr);
		(void)tell(error, &attr);
		return 0;
	case USERFS_RELEASE:
		local_attr(&attr);
		(void)close(daemon_local);
		daemon_local = -1;
		operations->release(context, ask.node, 7U, ask.flags, &attr);
		(void)tell(0, &attr);
		return 0;
	default:
		error = ENOSYS;
		break;
	}
	if (error != 0)
		(void)tell(error, NULL);
	return 0;
}

int
userfs_answer_error(
	struct userfs_call *call,
	int error)
{
	(void)call;
	return tell(error, NULL);
}

int
userfs_answer_done(
	struct userfs_call *call)
{
	(void)call;
	return tell(0, NULL);
}

int
userfs_answer_attr(
	struct userfs_call *call,
	const struct userfs_attr *attr)
{
	(void)call;
	return tell(0, attr);
}

int
userfs_answer_rename(
	struct userfs_call *call,
	const struct userfs_attr *moved,
	uint64_t replaced,
	uint32_t replaced_nlink)
{
	(void)call;
	(void)replaced;
	(void)replaced_nlink;
	return tell(0, moved);
}

int
userfs_answer_open(
	struct userfs_call *call,
	int descriptor,
	uint32_t flags,
	const struct userfs_attr *attr)
{
	(void)call;
	(void)flags;
	daemon_local = dup(descriptor);
	return tell(0, attr);
}

int
userfs_answer_list(
	struct userfs_call *call,
	struct userfs_list *list)
{
	(void)call;
	(void)list;
	return tell(0, NULL);
}

int
userfs_fill(
	struct userfs_session *session,
	uint64_t content,
	uint64_t offset,
	const void *bytes,
	size_t length)
{
	(void)session;
	(void)content;
	return pwrite(daemon_local, bytes, length, (off_t)offset) == (ssize_t)length ? 0 : EIO;
}

int
userfs_list_begin(
	const char *directory,
	struct userfs_list **result)
{
	static struct userfs_list list;

	(void)directory;
	*result = &list;
	return 0;
}

int
userfs_list_add(
	struct userfs_list *list,
	uint64_t node,
	uint32_t type,
	const char *name)
{
	(void)list;
	(void)node;
	(void)type;
	(void)name;
	return 0;
}

void
userfs_list_end(
	struct userfs_list *list)
{
	(void)list;
}

/* The test, which plays the kernel. */

/* Starts a daemon in the work directory, whose arguments are relative to it. */
static void
daemon_start(void)
{
	char *arguments[] = {
		"userfs-sample", "-c", "cache", "-b", "boot", "source", "mnt", NULL
	};
	int pair[2];

	if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) != 0)
		give_up("socketpair");
	daemon_pid = fork();
	if (daemon_pid < 0)
		give_up("fork");
	if (daemon_pid == 0) {
		(void)close(pair[0]);
		daemon_socket = pair[1];
		if (chdir(work) != 0)
			_exit(127);
		_exit(sample_main(7, arguments));
	}
	(void)close(pair[1]);
	test_socket = pair[0];
}

static void
daemon_kill(void)
{
	(void)kill(daemon_pid, SIGKILL);
	if (waitpid(daemon_pid, NULL, 0) != daemon_pid)
		give_up("waitpid");
	(void)close(test_socket);
}

/* Sends one request and waits for its answer. */
static int
ask_daemon(
	uint32_t kind,
	uint64_t node,
	const char *name,
	uint32_t flags,
	struct userfs_attr *attr)
{
	struct ask ask;
	struct told told;

	memset(&ask, 0, sizeof(ask));
	ask.kind = kind;
	ask.flags = flags;
	ask.node = node;
	(void)snprintf(ask.name, sizeof(ask.name), "%s", name);
	if (send(test_socket, &ask, sizeof(ask), 0) != (ssize_t)sizeof(ask))
		give_up("send");
	if (recv(test_socket, &told, sizeof(told), 0) != (ssize_t)sizeof(told))
		give_up("recv");
	if (attr != NULL)
		*attr = told.attr;
	return told.error;
}

/*
 * What the kernel does with a node it is told of: a number it knows must be
 * of the same type, or the caller gets EIO; that it is the same file is the
 * daemon's promise.  Gives 0 when the number is good.
 */
static int
kernel_takes(
	const struct userfs_attr *attr,
	const char *name)
{
	unsigned i;

	for (i = 0U; i < known_count; i++) {
		if (known[i].node != attr->node)
			continue;
		if (known[i].type != (attr->mode & S_IFMT))
			return EIO;
		return strcmp(known[i].name, name) == 0 ? 0 : EEXIST;
	}
	if (known_count == sizeof(known) / sizeof(known[0]))
		give_up("too many nodes");
	known[known_count].node = attr->node;
	known[known_count].type = attr->mode & S_IFMT;
	(void)snprintf(known[known_count].name, sizeof(known[0].name), "%s", name);
	known_count++;
	return 0;
}

static void
sleep_ms(
	long milliseconds)
{
	struct timespec pause;

	pause.tv_sec = 0;
	pause.tv_nsec = milliseconds * 1000000L;
	(void)nanosleep(&pause, NULL);
}

/* The numbers of a daemon that died are never those of other files of the next one. */
static void
test_numbers_after_takeover(void)
{
	struct userfs_attr attr;
	char name[32];
	unsigned i;

	known_count = 0U;
	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_GETATTR, USERFS_ROOT_NODE, "", 0U, &attr), 0);
	CHECK_EQ(attr.node, USERFS_ROOT_NODE);
	for (i = 0U; i < FILE_COUNT; i++) {
		(void)snprintf(name, sizeof(name), "f%u", i);
		CHECK_EQ(ask_daemon(USERFS_CREATE, USERFS_ROOT_NODE, name, 0U, &attr), 0);
		CHECK_EQ(kernel_takes(&attr, name), 0);
	}
	CHECK_EQ(ask_daemon(USERFS_MKDIR, USERFS_ROOT_NODE, "area", 0U, &attr), 0);
	CHECK_EQ(kernel_takes(&attr, "area"), 0);
	daemon_kill();

	/* The next daemon is asked in another order. */
	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_LOOKUP, USERFS_ROOT_NODE, "area", 0U, &attr), 0);
	CHECK_EQ(kernel_takes(&attr, "area"), 0);
	for (i = FILE_COUNT; i > 0U; i--) {
		(void)snprintf(name, sizeof(name), "f%u", i - 1U);
		CHECK_EQ(ask_daemon(USERFS_LOOKUP, USERFS_ROOT_NODE, name, 0U, &attr), 0);
		CHECK_EQ(kernel_takes(&attr, name), 0);
	}
	CHECK_EQ(ask_daemon(USERFS_GETATTR, USERFS_ROOT_NODE, "", 0U, &attr), 0);
	CHECK_EQ(attr.node, USERFS_ROOT_NODE);

	/* A number never given is a node that is gone. */
	CHECK_EQ(ask_daemon(USERFS_GETATTR, 2U, "", 0U, &attr), ESTALE);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, 0U, "", 0U, &attr), ESTALE);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, UINT64_MAX, "", 0U, &attr), ESTALE);
	daemon_kill();
}

/* The times a program saw at the end of its writes stay after the copy back. */
static void
test_times_after_release(void)
{
	struct userfs_attr attr;
	struct userfs_attr local;
	struct stat status;
	char path[PATH_MAX + 32];
	uint64_t node;

	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_CREATE, USERFS_ROOT_NODE, "written", 0U, &attr), 0);
	node = attr.node;
	sleep_ms(30L);
	CHECK_EQ(ask_daemon(USERFS_OPEN, node, "", 0U, &attr), 0);
	CHECK_EQ(ask_daemon(USERFS_MODIFY, node, "", 0U, NULL), 0);
	CHECK_EQ(ask_daemon(WRITE_LOCAL, node, "bytes", 0U, &local), 0);
	CHECK_EQ(local.size, 5U);
	sleep_ms(30L);
	CHECK_EQ(ask_daemon(USERFS_RELEASE, node, "", USERFS_RELEASE_MODIFIED, NULL), 0);

	/* Every answer that carries attributes keeps them. */
	CHECK_EQ(ask_daemon(USERFS_GETATTR, node, "", 0U, &attr), 0);
	CHECK_EQ(attr.size, 5U);
	CHECK_EQ(attr.mtime, local.mtime);
	CHECK_EQ(attr.mtime_nsec, local.mtime_nsec);
	CHECK_EQ(attr.ctime, local.ctime);
	CHECK_EQ(attr.ctime_nsec, local.ctime_nsec);
	CHECK_EQ(ask_daemon(USERFS_LOOKUP, USERFS_ROOT_NODE, "written", 0U, &attr), 0);
	CHECK_EQ(attr.node, node);
	CHECK_EQ(attr.ctime_nsec, local.ctime_nsec);
	CHECK_EQ(ask_daemon(USERFS_OPEN, node, "", 0U, &attr), 0);
	CHECK_EQ(attr.size, 5U);
	CHECK_EQ(attr.ctime_nsec, local.ctime_nsec);
	CHECK_EQ(ask_daemon(USERFS_RELEASE, node, "", 0U, NULL), 0);

	/* A later change of the file elsewhere is shown. */
	(void)snprintf(path, sizeof(path), "%s/source/written", work);
	CHECK_EQ(chmod(path, 0600), 0);
	CHECK_EQ(stat(path, &status), 0);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, node, "", 0U, &attr), 0);
	CHECK_EQ(attr.mode & 0777U, 0600U);
	CHECK_EQ(attr.ctime, status.st_ctim.tv_sec);
	CHECK_EQ(attr.ctime_nsec, status.st_ctim.tv_nsec);
	daemon_kill();
}

/* A daemon does not keep the directory it was started in, which may be in its own mount. */
static void
test_leaves_directory(void)
{
	struct userfs_attr attr;
	char path[64];
	char target[PATH_MAX];
	ssize_t length;
	int status;

	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_GETATTR, USERFS_ROOT_NODE, "", 0U, &attr), 0);
	(void)snprintf(path, sizeof(path), "/proc/%ld/cwd", (long)daemon_pid);
	length = readlink(path, target, sizeof(target) - 1U);
	CHECK_EQ(length > 0, 1);
	target[length > 0 ? length : 0] = '\0';
	CHECK_EQ(strcmp(target, "/"), 0);

	/* The relative cache directory still works. */
	CHECK_EQ(ask_daemon(USERFS_LOOKUP, USERFS_ROOT_NODE, "written", 0U, &attr), 0);
	CHECK_EQ(ask_daemon(USERFS_OPEN, attr.node, "", USERFS_OPEN_TRUNCATE, &attr), 0);
	CHECK_EQ(ask_daemon(USERFS_RELEASE, attr.node, "", USERFS_RELEASE_UNUSED, NULL), 0);
	(void)kill(daemon_pid, SIGTERM);
	if (waitpid(daemon_pid, &status, 0) != daemon_pid)
		give_up("waitpid");
	(void)close(test_socket);
	CHECK_EQ(WIFEXITED(status) != 0 && WEXITSTATUS(status) == 0, 1);
}

int
main(void)
{
	const char *temporary;
	char path[PATH_MAX + 16];

	(void)setvbuf(stdout, NULL, _IOLBF, 0U);
	temporary = getenv("TMPDIR");
	if (temporary == NULL)
		give_up("TMPDIR");
	(void)snprintf(work, sizeof(work), "%s/sample.XXXXXX", temporary);
	if (mkdtemp(work) == NULL)
		give_up(work);
	(void)snprintf(path, sizeof(path), "%s/source", work);
	CHECK_EQ(mkdir(path, 0755), 0);
	(void)snprintf(path, sizeof(path), "%s/cache", work);
	CHECK_EQ(mkdir(path, 0755), 0);
	(void)snprintf(path, sizeof(path), "%s/mnt", work);
	CHECK_EQ(mkdir(path, 0755), 0);

	test_numbers_after_takeover();
	test_times_after_release();
	test_leaves_directory();

	printf("checks: %u\n", test_checks);
	if (test_failures != 0U) {
		printf("userfs-sample-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}
	printf("userfs-sample-host-test: PASS\n");
	return 0;
}
