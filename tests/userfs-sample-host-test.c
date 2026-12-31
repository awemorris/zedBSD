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
 * that died with the daemon that takes the mount over, and the programs whose
 * current directory is such a node.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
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
	uint32_t mode;
	int64_t mtime;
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
int __real_journal_copy(int source, const char *cache_path, const char *like, const struct timespec *mtime, char *temporary, size_t room);
int __wrap_journal_copy(int source, const char *cache_path, const char *like, const struct timespec *mtime, char *temporary, size_t room);

static unsigned test_checks;
static unsigned test_failures;

static struct userfs_session the_session;
static int daemon_socket = -1;		/* in the daemon: requests come and answers go here */
static int daemon_local = -1;		/* in the daemon: the local file it gave */

static int test_socket = -1;		/* in the test: the other end */
static pid_t daemon_pid;
static rlim_t daemon_file_limit;	/* the most bytes a file of the next daemon may grow to; 0 is no limit */
static char work[PATH_MAX];

/* Where the daemon's copy back stops: nowhere, before the copy is made, or before it takes its place. */
enum hold {
	HOLD_NOWHERE,
	HOLD_BEFORE_COPY,
	HOLD_BEFORE_REPLACE
};
static enum hold hold_at;		/* of the next daemon */
static int hold_reached[2];		/* the daemon says here that it stopped */
static int hold_over[2];		/* and goes on after a byte from here */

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

/* Says that the copy back stopped, and waits until it may go on. */
static void
hold_here(void)
{
	char byte;

	byte = 0;
	if (write(hold_reached[1], &byte, 1U) != 1 || read(hold_over[0], &byte, 1U) != 1)
		_exit(126);
}

/* The daemon's journal_copy(), which stops where the test wants it to. */
int
__wrap_journal_copy(
	int source,
	const char *cache_path,
	const char *like,
	const struct timespec *mtime,
	char *temporary,
	size_t room)
{
	int error;

	if (hold_at == HOLD_BEFORE_COPY)
		hold_here();
	error = __real_journal_copy(source, cache_path, like, mtime, temporary, room);
	if (hold_at == HOLD_BEFORE_REPLACE)
		hold_here();
	return error;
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
	case USERFS_SETATTR:
		memset(&attr, 0, sizeof(attr));
		attr.node = ask.node;
		attr.mode = ask.mode;
		attr.mtime = ask.mtime;
		error = operations->setattr(context, &call, ask.node, ask.flags, &attr);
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
		if (daemon_file_limit != 0U) {
			struct rlimit limit;

			limit.rlim_cur = daemon_file_limit;
			limit.rlim_max = daemon_file_limit;
			(void)signal(SIGXFSZ, SIG_IGN);
			if (setrlimit(RLIMIT_FSIZE, &limit) != 0)
				_exit(127);
		}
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

/* Sends a request and waits for its answer. */
static int
ask_send(
	const struct ask *ask,
	struct userfs_attr *attr)
{
	struct told told;

	if (send(test_socket, ask, sizeof(*ask), 0) != (ssize_t)sizeof(*ask))
		give_up("send");
	if (recv(test_socket, &told, sizeof(told), 0) != (ssize_t)sizeof(told))
		give_up("recv");
	if (attr != NULL)
		*attr = told.attr;
	return told.error;
}

/* Sends a request about one node. */
static int
ask_daemon(
	uint32_t kind,
	uint64_t node,
	const char *name,
	uint32_t flags,
	struct userfs_attr *attr)
{
	struct ask ask;

	memset(&ask, 0, sizeof(ask));
	ask.kind = kind;
	ask.flags = flags;
	ask.node = node;
	(void)snprintf(ask.name, sizeof(ask.name), "%s", name);
	return ask_send(&ask, attr);
}

/* Sends a RENAME. */
static int
ask_rename(
	uint64_t from,
	const char *name,
	uint64_t to,
	const char *new_name)
{
	struct ask ask;

	memset(&ask, 0, sizeof(ask));
	ask.kind = USERFS_RENAME;
	ask.node = from;
	ask.node2 = to;
	(void)snprintf(ask.name, sizeof(ask.name), "%s", name);
	(void)snprintf(ask.name2, sizeof(ask.name2), "%s", new_name);
	return ask_send(&ask, NULL);
}

/* The number the daemon answers for a name; 0 when it answers an error. */
static uint64_t
number_of(
	uint64_t directory,
	const char *name)
{
	struct userfs_attr attr;

	if (ask_daemon(USERFS_LOOKUP, directory, name, 0U, &attr) != 0)
		return 0U;
	return attr.node;
}

/* Gives a path under the work directory. */
static void
work_path(
	const char *relative,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/%s", work, relative);
}

static void
make_directory(
	const char *relative)
{
	char path[PATH_MAX + 64];

	work_path(relative, path, sizeof(path));
	CHECK_EQ(mkdir(path, 0755), 0);
}

static void
make_file(
	const char *relative)
{
	char path[PATH_MAX + 64];
	int descriptor;

	work_path(relative, path, sizeof(path));
	descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
	CHECK_EQ(descriptor >= 0, 1);
	if (descriptor >= 0)
		(void)close(descriptor);
}

/* Changes one byte of the table of node numbers, the first of its second line. */
static void
spoil_table(void)
{
	char path[PATH_MAX + 64];
	char bytes[4096];
	const char *end;
	ssize_t got;
	int descriptor;

	work_path("cache/numbers", path, sizeof(path));
	descriptor = open(path, O_RDWR);
	CHECK_EQ(descriptor >= 0, 1);
	got = read(descriptor, bytes, sizeof(bytes) - 1U);
	CHECK_EQ(got > 0, 1);
	bytes[got > 0 ? got : 0] = '\0';
	end = strchr(bytes, '\n');
	CHECK_EQ(end != NULL && end[1] != '\0', 1);
	CHECK_EQ(pwrite(descriptor, "x", 1U, end == NULL ? 0 : (off_t)(end + 1 - bytes)), 1);
	(void)close(descriptor);
}

/* The size of the table of node numbers; 0 when it is not there. */
static off_t
table_size(void)
{
	char path[PATH_MAX + 64];
	struct stat status;

	work_path("cache/numbers", path, sizeof(path));
	if (stat(path, &status) != 0)
		return 0;
	return status.st_size;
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

/* Sends a SETATTR of a mode, or of a modification time. */
static void
ask_setattr(
	uint64_t node,
	uint32_t flags,
	uint32_t mode,
	int64_t mtime,
	struct userfs_attr *attr)
{
	struct ask ask;

	memset(&ask, 0, sizeof(ask));
	ask.kind = USERFS_SETATTR;
	ask.flags = flags;
	ask.node = node;
	ask.mode = mode;
	ask.mtime = mtime;
	CHECK_EQ(ask_send(&ask, attr), 0);
}

/*
 * What tar does after its last close: it may give the file its name, then its
 * mode and its time.  The copy back of the RELEASE is still under way, and
 * must not put the older ones back.
 */
static void
test_attributes_during_release(
	enum hold hold,
	int renames,
	const char *name)
{
	struct userfs_attr attr;
	struct userfs_attr last;
	struct stat status;
	struct told told;
	struct ask ask;
	char path[PATH_MAX + 64];
	char first[64];
	char byte;
	uint64_t node;

	if (pipe(hold_reached) != 0 || pipe(hold_over) != 0)
		give_up("pipe");
	hold_at = hold;
	daemon_start();

	/* A file under its first name, written and closed. */
	(void)snprintf(first, sizeof(first), "%s%s", name, renames != 0 ? ".part" : "");
	CHECK_EQ(ask_daemon(USERFS_CREATE, USERFS_ROOT_NODE, first, 0U, &attr), 0);
	node = attr.node;
	ask_setattr(node, USERFS_SET_MODE, 0600U, 0, NULL);
	CHECK_EQ(ask_daemon(USERFS_OPEN, node, "", 0U, &attr), 0);
	CHECK_EQ(ask_daemon(USERFS_MODIFY, node, "", 0U, NULL), 0);
	CHECK_EQ(ask_daemon(WRITE_LOCAL, node, "bytes", 0U, NULL), 0);
	memset(&ask, 0, sizeof(ask));
	ask.kind = USERFS_RELEASE;
	ask.flags = USERFS_RELEASE_MODIFIED;
	ask.node = node;
	if (send(test_socket, &ask, sizeof(ask), 0) != (ssize_t)sizeof(ask))
		give_up("send");
	if (read(hold_reached[0], &byte, 1U) != 1)
		give_up("the copy back");

	/* The changes made in the meantime. */
	if (renames != 0)
		CHECK_EQ(ask_rename(USERFS_ROOT_NODE, first, USERFS_ROOT_NODE, name), 0);
	ask_setattr(node, USERFS_SET_MODE, 0640U, 0, NULL);
	ask_setattr(node, USERFS_SET_MTIME, 0U, 1577934240, &last);
	CHECK_EQ(last.mode & 0777U, 0640U);
	CHECK_EQ(last.mtime, 1577934240);
	CHECK_EQ(last.size, 5U);

	/* The copy back ends. */
	sleep_ms(30L);
	if (write(hold_over[1], &byte, 1U) != 1)
		give_up("write");
	if (recv(test_socket, &told, sizeof(told), 0) != (ssize_t)sizeof(told))
		give_up("recv");

	/* The daemon goes on answering what it answered last. */
	CHECK_EQ(ask_daemon(USERFS_GETATTR, node, "", 0U, &attr), 0);
	CHECK_EQ(attr.size, 5U);
	CHECK_EQ(attr.mode & 0777U, 0640U);
	CHECK_EQ(attr.mtime, 1577934240);
	CHECK_EQ(attr.mtime_nsec, 0U);
	CHECK_EQ(attr.ctime, last.ctime);
	CHECK_EQ(attr.ctime_nsec, last.ctime_nsec);
	CHECK_EQ(number_of(USERFS_ROOT_NODE, name), node);

	/* The source has it all, and nothing else is left there. */
	(void)snprintf(path, sizeof(path), "%s/source/%s", work, name);
	CHECK_EQ(stat(path, &status), 0);
	CHECK_EQ(status.st_size, 5);
	CHECK_EQ(status.st_mode & 0777U, 0640U);
	CHECK_EQ(status.st_mtim.tv_sec, 1577934240);
	CHECK_EQ(status.st_mtim.tv_nsec, 0);

	hold_at = HOLD_NOWHERE;
	daemon_kill();
	(void)close(hold_reached[0]);
	(void)close(hold_reached[1]);
	(void)close(hold_over[0]);
	(void)close(hold_over[1]);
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

/*
 * The next daemon of the same boot knows the numbers of the one that died, so
 * that a node of a program's current directory is good before any name is
 * looked up, and a number of a file that is gone stays gone.
 */
static void
test_numbers_kept(void)
{
	struct userfs_attr attr;
	uint64_t tree;
	uint64_t sub;
	uint64_t b;
	uint64_t moved;
	uint64_t inside;
	uint64_t gone;
	uint64_t g;
	uint64_t h;
	uint64_t again;

	make_directory("source/tree");
	make_directory("source/tree/sub");
	make_file("source/tree/sub/b");
	make_directory("source/tree/old");
	make_file("source/tree/old/inside");
	make_file("source/tree/gone");
	make_file("source/tree/g");
	make_file("source/tree/h");

	daemon_start();
	tree = number_of(USERFS_ROOT_NODE, "tree");
	sub = number_of(tree, "sub");
	b = number_of(sub, "b");
	moved = number_of(tree, "old");
	inside = number_of(moved, "inside");
	gone = number_of(tree, "gone");
	g = number_of(tree, "g");
	h = number_of(tree, "h");
	CHECK_EQ(tree != 0U && sub != 0U && b != 0U && moved != 0U && inside != 0U, 1);
	CHECK_EQ(gone != 0U && g != 0U && h != 0U, 1);
	CHECK_EQ(ask_daemon(USERFS_UNLINK, tree, "gone", 0U, NULL), 0);
	CHECK_EQ(ask_rename(tree, "old", tree, "new"), 0);
	CHECK_EQ(ask_rename(tree, "g", tree, "h"), 0);
	daemon_kill();

	/* The numbers are good before any name is looked up. */
	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_GETATTR, sub, "", 0U, &attr), 0);
	CHECK_EQ(attr.node, sub);
	CHECK_EQ(attr.mode & S_IFMT, S_IFDIR);
	CHECK_EQ(ask_daemon(USERFS_OPENDIR, sub, "", 0U, NULL), 0);
	CHECK_EQ(number_of(sub, "b"), b);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, b, "", 0U, &attr), 0);
	CHECK_EQ(attr.mode & S_IFMT, S_IFREG);
	CHECK_EQ(number_of(USERFS_ROOT_NODE, "tree"), tree);
	CHECK_EQ(number_of(tree, "sub"), sub);

	/* A directory given another name, and what is below it, are at the new path. */
	CHECK_EQ(ask_daemon(USERFS_GETATTR, moved, "", 0U, &attr), 0);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, inside, "", 0U, &attr), 0);
	CHECK_EQ(number_of(moved, "inside"), inside);
	CHECK_EQ(number_of(tree, "new"), moved);

	/* A removed or replaced file keeps its number, which is gone. */
	CHECK_EQ(ask_daemon(USERFS_GETATTR, gone, "", 0U, &attr), ESTALE);
	CHECK_EQ(ask_daemon(USERFS_OPEN, gone, "", 0U, &attr), ESTALE);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, h, "", 0U, &attr), ESTALE);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, g, "", 0U, &attr), 0);
	CHECK_EQ(number_of(tree, "h"), g);
	CHECK_EQ(ask_daemon(USERFS_CREATE, tree, "gone", 0U, &attr), 0);
	again = attr.node;
	CHECK_EQ(again != gone && again != 0U, 1);
	daemon_kill();

	/* What the second daemon learnt is kept too. */
	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_GETATTR, again, "", 0U, &attr), 0);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, gone, "", 0U, &attr), ESTALE);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, sub, "", 0U, &attr), 0);
	daemon_kill();
}

/* Names with the bytes that split a line are carried over. */
static void
test_numbers_of_odd_names(void)
{
	static const char *const names[] = { "sp ace", "new\nline", "per%cent", "%41", "tab\there" };
	struct userfs_attr attr;
	uint64_t numbers[sizeof(names) / sizeof(names[0])];
	uint64_t directory;
	uint64_t below;
	char path[64];
	unsigned i;

	make_directory("source/odd dir");
	make_file("source/odd dir/x y");
	for (i = 0U; i < sizeof(names) / sizeof(names[0]); i++) {
		(void)snprintf(path, sizeof(path), "source/%s", names[i]);
		make_file(path);
	}

	daemon_start();
	for (i = 0U; i < sizeof(names) / sizeof(names[0]); i++) {
		numbers[i] = number_of(USERFS_ROOT_NODE, names[i]);
		CHECK_EQ(numbers[i] != 0U, 1);
	}
	directory = number_of(USERFS_ROOT_NODE, "odd dir");
	below = number_of(directory, "x y");
	CHECK_EQ(directory != 0U && below != 0U, 1);
	daemon_kill();

	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_GETATTR, below, "", 0U, &attr), 0);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, directory, "", 0U, &attr), 0);
	for (i = 0U; i < sizeof(names) / sizeof(names[0]); i++) {
		CHECK_EQ(ask_daemon(USERFS_GETATTR, numbers[i], "", 0U, &attr), 0);
		CHECK_EQ(number_of(USERFS_ROOT_NODE, names[i]), numbers[i]);
	}
	daemon_kill();
}

/*
 * A table of another boot, or one that is not whole, is not used: none of its
 * numbers is given again.  A last line without its end is the only one lost.
 */
static void
test_numbers_discarded(void)
{
	static const char boot[] = "0123456789abcdef0123456789abcdef";
	struct userfs_attr attr;
	uint64_t tree;
	uint64_t sub;
	uint64_t tail;
	uint64_t next;
	char path[PATH_MAX + 64];
	int descriptor;

	/* The machine stopped: the value of the boot is another one. */
	daemon_start();
	tree = number_of(USERFS_ROOT_NODE, "tree");
	CHECK_EQ(tree != 0U, 1);
	daemon_kill();
	work_path("boot", path, sizeof(path));
	descriptor = open(path, O_WRONLY | O_TRUNC);
	CHECK_EQ(descriptor >= 0, 1);
	CHECK_EQ(write(descriptor, boot, sizeof(boot) - 1U), (ssize_t)(sizeof(boot) - 1U));
	(void)close(descriptor);
	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_GETATTR, tree, "", 0U, &attr), ESTALE);
	next = number_of(USERFS_ROOT_NODE, "tree");
	CHECK_EQ(next != 0U && next != tree, 1);
	tree = next;
	sub = number_of(tree, "sub");
	CHECK_EQ(sub != 0U, 1);
	daemon_kill();

	/* A byte in the middle of the table is wrong. */
	spoil_table();
	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_GETATTR, tree, "", 0U, &attr), ESTALE);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, sub, "", 0U, &attr), ESTALE);
	next = number_of(USERFS_ROOT_NODE, "tree");
	CHECK_EQ(next != 0U && next != tree && next != sub, 1);
	tree = next;
	daemon_kill();

	/* The last line was not finished. */
	make_file("source/tail");
	daemon_start();
	tail = number_of(USERFS_ROOT_NODE, "tail");
	CHECK_EQ(tail != 0U, 1);
	daemon_kill();
	work_path("cache/numbers", path, sizeof(path));
	CHECK_EQ(truncate(path, table_size() - 1), 0);
	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_GETATTR, tail, "", 0U, &attr), ESTALE);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, tree, "", 0U, &attr), 0);
	CHECK_EQ(number_of(USERFS_ROOT_NODE, "tree"), tree);
	daemon_kill();
}

/*
 * A table that cannot be written is emptied: the mount goes on, and the next
 * daemon gives none of the numbers again.
 */
static void
test_numbers_not_kept(void)
{
	struct userfs_attr attr;
	uint64_t tree;
	uint64_t full;

	daemon_start();
	tree = number_of(USERFS_ROOT_NODE, "tree");
	CHECK_EQ(tree != 0U, 1);
	daemon_kill();

	make_file("source/full");
	daemon_file_limit = (rlim_t)table_size() + 4U;
	daemon_start();
	full = number_of(USERFS_ROOT_NODE, "full");
	CHECK_EQ(full != 0U, 1);
	CHECK_EQ(table_size(), 0);
	CHECK_EQ(number_of(USERFS_ROOT_NODE, "tree"), tree);
	daemon_kill();
	daemon_file_limit = 0U;

	daemon_start();
	CHECK_EQ(ask_daemon(USERFS_GETATTR, tree, "", 0U, &attr), ESTALE);
	CHECK_EQ(ask_daemon(USERFS_GETATTR, full, "", 0U, &attr), ESTALE);
	CHECK_EQ(number_of(USERFS_ROOT_NODE, "tree") != tree, 1);
	daemon_kill();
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
	test_attributes_during_release(HOLD_BEFORE_COPY, 0, "early");
	test_attributes_during_release(HOLD_BEFORE_REPLACE, 0, "late");
	test_attributes_during_release(HOLD_BEFORE_COPY, 1, "early-renamed");
	test_attributes_during_release(HOLD_BEFORE_REPLACE, 1, "late-renamed");
	test_leaves_directory();
	test_numbers_kept();
	test_numbers_of_odd_names();
	test_numbers_discarded();
	test_numbers_not_kept();

	printf("checks: %u\n", test_checks);
	if (test_failures != 0U) {
		printf("userfs-sample-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}
	printf("userfs-sample-host-test: PASS\n");
	return 0;
}
