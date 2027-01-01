/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The child processes of the operating-system layer on POSIX systems
 * (os-child.h).  zedBSD starts a child with sandbox_spawn and names the
 * shared file with shm_open and takes the name away at once.  Linux starts
 * it with fork and execve after moving the files handed over to their
 * numbers, closing every other one and setting the limits (the program then
 * confines itself), and uses memfd_create.  FreeBSD has no such isolation: it
 * starts no child.
 */

/* memfd_create, close_range and pipe2 are GNU extensions of the Linux C library. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "base/os-child.h"

#include "userland/desktop/portable.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__ZEDBSD__)
#include <sandbox.h>
#include <sys/mman.h>
#elif defined(__linux__)
#include <sys/mman.h>
#include <sys/prctl.h>
#endif

#if defined(__ZEDBSD__)
/* How many names a shared file tries before it gives up (the names of a run of the program rarely collide). */
#define OS_CHILD_NAME_TRIES	8
#endif

#if defined(__linux__)
/* The first descriptor number above every number a child's files take. */
#define OS_CHILD_ABOVE		((int)WB_OS_CHILD_FILES_MAX)

/* The limits a new child is given. */
struct os_child_limits {
	struct rlimit memory;
	struct rlimit cpu;
	struct rlimit write;
};
#endif

/*
 * The record of a child: its process ID.  It lives from wb_os_child_spawn
 * until wb_os_child_reap collects it.
 */
struct wb_os_child {
	pid_t pid;
};

#if defined(__ZEDBSD__)
/*
 * The number that sets the next shared file's name apart from the last one's.
 * It only grows, and every thread takes its own with one atomic addition.
 */
static unsigned os_child_name_serial;
#endif

/* Forward declarations. */
static int os_child_error(int error);
#if defined(__ZEDBSD__) || defined(__linux__)
static int os_child_plan_check(const struct wb_os_child_plan *plan);
static int os_child_reapable(void);
static int os_child_start(const struct wb_os_child_plan *plan, pid_t *pid);
#endif
#if defined(__linux__)
static int os_child_limits_make(const struct wb_os_child_plan *plan, struct os_child_limits *limits);
static int os_child_limit_make(int resource, uint64_t requested, struct rlimit *limit);
static int os_child_status_pipe(int *read_end, int *write_end);
static int os_child_status_read(int descriptor, pid_t pid);
static PORTABLE_NORETURN void os_child_run(const struct wb_os_child_plan *plan, const struct os_child_limits *limits, int status);
static void os_child_default_signals(void);
static PORTABLE_NORETURN void os_child_fail(int status, int error);
#endif

/*
 * Reports whether this system can start an isolated child.
 */
int
wb_os_child_available(
	void)
{
#if defined(__ZEDBSD__) || defined(__linux__)
	/* The system isolates a child. */
	return 1;
#else
	/* No isolation here. */
	return 0;
#endif
}

/*
 * Reports whether there is a program at path that may be run.
 */
int
wb_os_child_program(
	const char *path)
{
	int denied;

	/* Its file has to be there, and to be executable. */
	denied = access(path, X_OK);
	if (denied != 0)
		return 0;

	/* Succeeded: it can be run. */
	return 1;
}

/*
 * Creates a file with no name to share with a child.
 */
int
wb_os_child_shared_file(
	size_t size,
	int *descriptor)
{
#if defined(__ZEDBSD__)
	char name[64];
	unsigned serial;
	uint32_t mix;
	long process;
	int attempt;
	int made;
	int status;
	int error;
#elif defined(__linux__)
	int made;
	int status;
	int error;
#endif

	/* Refuses a call that names no place for the descriptor. */
	if (descriptor == NULL)
		return EINVAL;
	*descriptor = -1;

	/* Refuses an empty file, or one larger than a file offset reaches. */
	if (size == 0U || (uint64_t)size > (uint64_t)INT64_MAX)
		return EINVAL;

#if defined(__ZEDBSD__)
	/*
	 * Makes an object under a name of its own, trying again while the name is
	 * taken.  Random bytes in the name keep another user, who may write to the
	 * directory of the objects, from taking it beforehand.
	 */
	made = -1;
	process = (long)getpid();
	for (attempt = 0; attempt < OS_CHILD_NAME_TRIES; attempt++) {
		status = getentropy(&mix, sizeof(mix));
		if (status != 0) {
			error = errno;
			return os_child_error(error);
		}

		serial = portable_atomic_fetch_add(&os_child_name_serial, 1U, PORTABLE_RELAXED);
		(void)snprintf(name, sizeof(name), "/browser-child-%ld-%u-%08lx", process, serial, (unsigned long)mix);
		made = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
		if (made >= 0)
			break;
		error = errno;
		if (error != EEXIST)
			return os_child_error(error);
	}

	/* Every name was taken. */
	if (made < 0)
		return EEXIST;

	/* Takes the name away at once: only the descriptors name the object now. */
	status = shm_unlink(name);
	if (status != 0) {
		error = errno;
		(void)close(made);
		return os_child_error(error);
	}
#elif defined(__linux__)
	/* Makes an object that has no name at all, whose size can be sealed. */
	made = memfd_create("browser-child", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (made < 0) {
		error = errno;
		return os_child_error(error);
	}
#else
	/* No child can be started here, so nothing is shared with one. */
	return ENOTSUP;
#endif

#if defined(__ZEDBSD__) || defined(__linux__)
	/* Gives it its size. */
	status = ftruncate(made, (off_t)size);
	if (status != 0) {
		error = errno;
		(void)close(made);
		return os_child_error(error);
	}

#if defined(__linux__)
	/* Seals the size, so neither side can shrink or grow it (zedBSD's sandbox refuses ftruncate itself). */
	status = fcntl(made, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
	if (status != 0) {
		error = errno;
		(void)close(made);
		return os_child_error(error);
	}
#endif

	/* Succeeded: the caller holds the only name of the object. */
	*descriptor = made;
	return 0;
#endif
}

/*
 * Creates a pipe to talk to a child over.
 */
int
wb_os_child_pipe(
	int toward_child,
	int *parent_end,
	int *child_end)
{
	int ends[2];
	int mine;
	int theirs;
	int flags;
	int status;
	int error;

	/* Refuses a call that names no place for the ends. */
	if (parent_end == NULL || child_end == NULL)
		return EINVAL;
	*parent_end = -1;
	*child_end = -1;

	/* A pipe whose ends a later program does not inherit. */
	status = pipe2(ends, O_CLOEXEC);
	if (status != 0) {
		error = errno;
		return os_child_error(error);
	}

	/* The caller's end is the writing one when the child reads. */
	if (toward_child) {
		mine = ends[1];
		theirs = ends[0];
	} else {
		mine = ends[0];
		theirs = ends[1];
	}

	/* Makes the caller's end non-blocking and leaves the child's end as it is. */
	flags = fcntl(mine, F_GETFL);
	if (flags < 0) {
		error = errno;
		(void)close(ends[0]);
		(void)close(ends[1]);
		return os_child_error(error);
	}

	/* Sets the flag. */
	status = fcntl(mine, F_SETFL, flags | O_NONBLOCK);
	if (status != 0) {
		error = errno;
		(void)close(ends[0]);
		(void)close(ends[1]);
		return os_child_error(error);
	}

	/* Succeeded: both ends are open. */
	*parent_end = mine;
	*child_end = theirs;
	return 0;
}

/*
 * Starts a child.
 */
int
wb_os_child_spawn(
	const struct wb_os_child_plan *plan,
	struct wb_os_child **child)
{
#if defined(__ZEDBSD__) || defined(__linux__)
	struct wb_os_child *made;
	pid_t pid;
	int error;

	/* Refuses a call that names no place for the child. */
	if (child == NULL)
		return EINVAL;
	*child = NULL;

	/* Refuses a plan that cannot be carried out. */
	error = os_child_plan_check(plan);
	if (error != 0)
		return error;

	/* Refuses to start a child the system would collect by itself. */
	error = os_child_reapable();
	if (error != 0)
		return error;

	/* The record, made before the child so nothing can fail after it runs. */
	made = malloc(sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The child. */
	error = os_child_start(plan, &pid);
	if (error != 0) {
		free(made);

		/* The system's process limit is a lack of resources here, not a call to try again. */
		if (error == EAGAIN)
			return ENOMEM;
		return os_child_error(error);
	}

	/* Succeeded: the child runs, and it is the caller's to collect. */
	made->pid = pid;
	*child = made;
	return 0;
#else
	/* No isolation here, so no child. */
	if (child != NULL)
		*child = NULL;
	(void)plan;
	return ENOTSUP;
#endif
}

/*
 * Lowers a child's scheduling priority.
 */
int
wb_os_child_nice(
	struct wb_os_child *child,
	int nice)
{
	int status;
	int error;

	/* Refuses no child, or a priority that would raise it. */
	if (child == NULL)
		return EINVAL;
	if (nice < 0 || nice > 19)
		return EINVAL;

	/* Sets the priority of the child's process. */
	status = setpriority(PRIO_PROCESS, (id_t)child->pid, nice);
	if (status != 0) {
		error = errno;
		return os_child_error(error);
	}

	/* Succeeded: the child runs at the lower priority. */
	return 0;
}

/*
 * Ends a child at once.
 */
int
wb_os_child_kill(
	struct wb_os_child *child)
{
	int status;
	int error;

	/* Refuses no child. */
	if (child == NULL)
		return EINVAL;

	/* Ends it; a child that has ended and waits to be collected is not an error. */
	status = kill(child->pid, SIGKILL);
	if (status != 0) {
		error = errno;
		if (error != ESRCH)
			return os_child_error(error);
	}

	/* Succeeded: the child is ending or has ended. */
	return 0;
}

/*
 * Collects a child that has ended.
 */
int
wb_os_child_reap(
	struct wb_os_child *child,
	int block,
	struct wb_os_child_end *end)
{
#if defined(__ZEDBSD__) || defined(__linux__)
	struct rusage usage;
	pid_t ended;
	uint64_t milliseconds;
	int options;
	int wait_status;
	int signalled;
	int error;

	/* Refuses no child, or no place for how it ended. */
	if (child == NULL || end == NULL)
		return EINVAL;
	memset(end, 0, sizeof(*end));

	/* Looks only, unless the caller waits. */
	options = WNOHANG;
	if (block)
		options = 0;

	/* Takes the child's end, going on when a signal cuts the wait short. */
	memset(&usage, 0, sizeof(usage));
	for (;;) {
		ended = wait4(child->pid, &wait_status, options, &usage);
		if (ended >= 0)
			break;
		error = errno;
		if (error != EINTR) {
			/* The record goes whatever went wrong: there is nothing left to collect it with. */
			free(child);
			if (error == ECHILD)
				return ECHILD;
			return EIO;
		}
	}

	/* Still running. */
	if (ended == 0)
		return EAGAIN;

	/* The processor time it used, both kinds. */
	milliseconds = (uint64_t)usage.ru_utime.tv_sec * 1000U + (uint64_t)usage.ru_utime.tv_usec / 1000U;
	milliseconds += (uint64_t)usage.ru_stime.tv_sec * 1000U + (uint64_t)usage.ru_stime.tv_usec / 1000U;
	end->cpu_ms = milliseconds;

	/* Ended by a signal, or by its own exit. */
	signalled = WIFSIGNALED(wait_status);
	if (signalled) {
		end->signalled = 1;
		end->code = WTERMSIG(wait_status);
	} else {
		end->code = WEXITSTATUS(wait_status);
	}

	/* Succeeded: it is collected and its record goes. */
	free(child);
	return 0;
#else
	/* No child was ever started here. */
	(void)child;
	(void)block;
	(void)end;
	return ENOTSUP;
#endif
}

/*
 * Waits until one of the descriptors can be read or written.
 */
int
wb_os_child_wait(
	struct wb_os_child_wait_item *items,
	size_t count,
	int timeout_ms)
{
	struct pollfd waits[WB_OS_CHILD_WAIT_MAX];
	size_t index;
	unsigned found;
	short events;
	int status;
	int error;

	/* Refuses too many items, or none named. */
	if (count > WB_OS_CHILD_WAIT_MAX)
		return EINVAL;
	if (count != 0U && items == NULL)
		return EINVAL;

	/* Never longer than one slice. */
	if (timeout_ms < 0 || timeout_ms > WB_OS_CHILD_WAIT_MS_MAX)
		timeout_ms = WB_OS_CHILD_WAIT_MS_MAX;

	/* Fills in what each descriptor is waited for (a skipped one is -1, which poll passes over). */
	for (index = 0U; index < count; index++) {
		items[index].found = 0U;
		if (items[index].descriptor < -1 || items[index].descriptor > INT_MAX)
			return EINVAL;
		events = 0;
		if ((items[index].wants & WB_OS_CHILD_READABLE) != 0U)
			events |= POLLIN;
		if ((items[index].wants & WB_OS_CHILD_WRITABLE) != 0U)
			events |= POLLOUT;
		waits[index].fd = (int)items[index].descriptor;
		waits[index].events = events;
		waits[index].revents = 0;
	}

	/* Waits; a signal ends the wait with nothing found. */
	status = poll(waits, (nfds_t)count, timeout_ms);
	if (status < 0) {
		error = errno;
		if (error == EINTR)
			return 0;
		return os_child_error(error);
	}

	/* Reports what was found on each. */
	for (index = 0U; index < count; index++) {
		found = 0U;
		if ((waits[index].revents & POLLIN) != 0)
			found |= WB_OS_CHILD_READABLE;
		if ((waits[index].revents & POLLOUT) != 0)
			found |= WB_OS_CHILD_WRITABLE;
		if ((waits[index].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0)
			found |= WB_OS_CHILD_HANGUP;
		items[index].found = found;
	}

	/* Succeeded: found says what can be done, or nothing. */
	return 0;
}

/*
 * Blocks SIGPIPE in the calling thread alone.
 */
int
wb_os_child_block_sigpipe(
	void)
{
	sigset_t set;
	int error;

	/* A set holding SIGPIPE alone. */
	(void)sigemptyset(&set);
	(void)sigaddset(&set, SIGPIPE);

	/* Added to the thread's mask. */
	error = pthread_sigmask(SIG_BLOCK, &set, NULL);
	if (error != 0)
		return os_child_error(error);

	/* Succeeded: a write to a gone reader now answers EPIPE. */
	return 0;
}

/*
 * Writes what fits to a descriptor.
 */
int
wb_os_child_write(
	int descriptor,
	const void *bytes,
	size_t length,
	size_t *written)
{
	ssize_t wrote;
	int error;

	/* Refuses a call that names no place for the count, or no bytes to write. */
	if (written == NULL)
		return EINVAL;
	*written = 0U;
	if (bytes == NULL && length != 0U)
		return EINVAL;

	/* Writes, going on when a signal cuts the write short. */
	for (;;) {
		wrote = write(descriptor, bytes, length);
		if (wrote >= 0)
			break;
		error = errno;
		if (error == EWOULDBLOCK)
			return EAGAIN;
		if (error != EINTR)
			return os_child_error(error);
	}

	/* Succeeded: part or all of the bytes went. */
	*written = (size_t)wrote;
	return 0;
}

/*
 * Reads what there is from a descriptor.
 */
int
wb_os_child_read(
	int descriptor,
	void *bytes,
	size_t capacity,
	size_t *count)
{
	ssize_t got;
	int error;

	/* Refuses a call that names no place for the count, or no place for the bytes. */
	if (count == NULL)
		return EINVAL;
	*count = 0U;
	if (bytes == NULL || capacity == 0U)
		return EINVAL;

	/* Reads, going on when a signal cuts the read short. */
	for (;;) {
		got = read(descriptor, bytes, capacity);
		if (got >= 0)
			break;
		error = errno;
		if (error == EWOULDBLOCK)
			return EAGAIN;
		if (error != EINTR)
			return os_child_error(error);
	}

	/* Succeeded: the bytes read, or none at the end of the file. */
	*count = (size_t)got;
	return 0;
}

/*
 * Reads exactly a length of a shared file from an offset.
 */
int
wb_os_child_read_at(
	int descriptor,
	void *bytes,
	size_t length,
	uint64_t offset)
{
	unsigned char *place;
	ssize_t got;
	size_t done;
	int error;

	/* Refuses no place for the bytes, or a range past the largest file offset. */
	if (bytes == NULL && length != 0U)
		return EINVAL;
	if (offset > (uint64_t)INT64_MAX || (uint64_t)length > (uint64_t)INT64_MAX - offset)
		return EINVAL;

	/* Reads piece by piece until the whole range is in. */
	place = bytes;
	done = 0U;
	while (done < length) {
		got = pread(descriptor, place + done, length - done, (off_t)(offset + done));
		if (got < 0) {
			error = errno;
			if (error == EINTR)
				continue;
			return os_child_error(error);
		}

		/* The file ends before the range does. */
		if (got == 0)
			return EIO;
		done += (size_t)got;
	}

	/* Succeeded: the whole range is read. */
	return 0;
}

/*
 * Closes a descriptor of this layer.
 */
void
wb_os_child_close(
	int descriptor)
{
	/* Nothing to close. */
	if (descriptor < 0)
		return;

	/* The descriptor goes even when the close reports a failure. */
	(void)close(descriptor);
}

/*
 * Turns a system error into one the layer reports (os.h): the values of the
 * group pass, the system-wide file limit is EMFILE, and anything else is EIO.
 */
static int
os_child_error(
	int error)
{
	int reported;

	/* Keeps the values the header names. */
	switch (error) {
	case 0:
	case EINVAL:
	case ENOENT:
	case EEXIST:
	case EACCES:
	case ENOTDIR:
	case ENAMETOOLONG:
	case ENOMEM:
	case ENOSPC:
	case ENOTSUP:
	case EAGAIN:
	case EMFILE:
	case EPERM:
	case EPIPE:
	case EBADF:
	case ENOEXEC:
	case ESRCH:
	case ECHILD:
		reported = error;
		break;
	case ENFILE:
		reported = EMFILE;
		break;
	default:
		reported = EIO;
		break;
	}

	/* Succeeded: the layer's value. */
	return reported;
}

#if defined(__ZEDBSD__) || defined(__linux__)

/* Checks a plan's program, arguments, limits and files. */
static int
os_child_plan_check(
	const struct wb_os_child_plan *plan)
{
	unsigned used;
	size_t index;
	int flags;
	int to;

	/* A program and its name. */
	if (plan == NULL || plan->path == NULL || plan->argv == NULL || plan->argv[0] == NULL)
		return EINVAL;

	/* Every limit set: 0 would give the child the caller's, often none at all. */
	if (plan->memory_max == 0U || plan->cpu_seconds == 0U || plan->write_max == 0U)
		return EINVAL;

	/* No more files than a child takes. */
	if (plan->file_count > WB_OS_CHILD_FILES_MAX)
		return EINVAL;

	/* A list for the files named. */
	if (plan->file_count != 0U && plan->files == NULL)
		return EINVAL;

	/* Each file open in the caller (before a pipe of the layer can take its number) and given a number of its own. */
	used = 0U;
	for (index = 0U; index < plan->file_count; index++) {
		to = plan->files[index].to;
		flags = fcntl(plan->files[index].from, F_GETFD);
		if (flags < 0)
			return EBADF;
		if (to < 0 || to >= (int)WB_OS_CHILD_FILES_MAX)
			return EINVAL;
		if ((used & (1U << to)) != 0U)
			return EINVAL;
		used |= 1U << to;
	}

	/* Succeeded: the plan can be carried out. */
	return 0;
}

/*
 * Refuses a child the system would collect by itself (SIGCHLD ignored, or
 * SA_NOCLDWAIT): its process ID could be another process's by the time it is
 * killed, and how it ended would be lost.  The process's setting is not
 * changed.
 */
static int
os_child_reapable(
	void)
{
	struct sigaction now;
	int status;
	int error;

	/* Reads the process's setting for its children. */
	status = sigaction(SIGCHLD, NULL, &now);
	if (status != 0) {
		error = errno;
		return os_child_error(error);
	}

	/* Ignored: the system collects the children itself. */
	if (now.sa_handler == SIG_IGN)
		return ECHILD;

	/* The same, asked by a flag. */
	if ((now.sa_flags & SA_NOCLDWAIT) != 0)
		return ECHILD;

	/* Succeeded: a child stays until it is collected. */
	return 0;
}

#endif

#if defined(__ZEDBSD__)

/* Starts the sandboxed child: the program's image, the files at their numbers, the limits, nothing else allowed. */
static int
os_child_start(
	const struct wb_os_child_plan *plan,
	pid_t *pid)
{
	struct sandbox_spawn request;
	struct sandbox_fd files[SANDBOX_FD_MAX];
	size_t index;
	pid_t started;
	int image;
	int error;

	/* The program's image. */
	image = open(plan->path, O_RDONLY | O_CLOEXEC);
	if (image < 0) {
		error = errno;
		return error;
	}

	/* The files handed over, each at its number. */
	memset(files, 0, sizeof(files));
	for (index = 0U; index < plan->file_count; index++) {
		files[index].from = plan->files[index].from;
		files[index].to = plan->files[index].to;
	}

	/* The request: the files, the limits, no call beyond the base set. */
	memset(&request, 0, sizeof(request));
	request.size = sizeof(request);
	request.image = image;
	request.fd_count = (uint32_t)plan->file_count;
	request.fds = (uint64_t)(uintptr_t)files;
	request.argv = (uint64_t)(uintptr_t)plan->argv;
	request.memory_max = plan->memory_max;
	request.cpu_seconds = plan->cpu_seconds;
	request.write_max = plan->write_max;

	/* Starts it, and lets the image go. */
	started = sandbox_spawn(&request);
	error = errno;
	(void)close(image);
	if (started < 0)
		return error;

	/* Succeeded: the child is in its sandbox. */
	*pid = started;
	return 0;
}

#elif defined(__linux__)

/*
 * Starts the child with fork and execve, and learns from a pipe whether the
 * program was reached: the pipe closes with nothing written when execve
 * succeeds, and carries the errno value of the step that failed otherwise.
 */
static int
os_child_start(
	const struct wb_os_child_plan *plan,
	pid_t *pid)
{
	struct os_child_limits limits;
	sigset_t every;
	sigset_t before;
	pid_t made;
	int read_end;
	int write_end;
	int error;

	/* The limits the child sets on itself, taken from the caller's own before the fork. */
	error = os_child_limits_make(plan, &limits);
	if (error != 0)
		return error;

	/* The pipe the child reports a failure over; neither end is a descriptor until it is made. */
	read_end = -1;
	write_end = -1;
	error = os_child_status_pipe(&read_end, &write_end);
	if (error != 0)
		return error;

	/* Blocks every signal, so none of the caller's handlers can run in the child before it resets them. */
	(void)sigfillset(&every);
	error = pthread_sigmask(SIG_SETMASK, &every, &before);
	if (error != 0) {
		(void)close(read_end);
		(void)close(write_end);
		return error;
	}

	/* The child; only async-signal-safe calls run in it until the program does. */
	made = fork();
	if (made < 0) {
		error = errno;
		(void)pthread_sigmask(SIG_SETMASK, &before, NULL);
		(void)close(read_end);
		(void)close(write_end);
		return error;
	}

	/* The child goes on in os_child_run. */
	if (made == 0) {
		(void)close(read_end);
		os_child_run(plan, &limits, write_end);
	}

	/* The calling thread takes its signals again. */
	(void)pthread_sigmask(SIG_SETMASK, &before, NULL);

	/* Learns whether the program was reached. */
	(void)close(write_end);
	error = os_child_status_read(read_end, made);
	(void)close(read_end);
	if (error != 0)
		return error;

	/* Succeeded: the program runs in the child. */
	*pid = made;
	return 0;
}

/* Works out the limits a child gets: the smaller of the caller's and the plan's. */
static int
os_child_limits_make(
	const struct wb_os_child_plan *plan,
	struct os_child_limits *limits)
{
	int error;

	/* Starts from an empty set. */
	memset(limits, 0, sizeof(*limits));

	/* The address space. */
	error = os_child_limit_make(RLIMIT_AS, plan->memory_max, &limits->memory);
	if (error != 0)
		return error;

	/* The processor time. */
	error = os_child_limit_make(RLIMIT_CPU, plan->cpu_seconds, &limits->cpu);
	if (error != 0)
		return error;

	/* The size of a written file. */
	error = os_child_limit_make(RLIMIT_FSIZE, plan->write_max, &limits->write);
	if (error != 0)
		return error;

	/* Succeeded: the limits are worked out. */
	return 0;
}

/* Lowers one of the caller's limits to a requested value, never raising it. */
static int
os_child_limit_make(
	int resource,
	uint64_t requested,
	struct rlimit *limit)
{
	int status;
	int error;

	/* The caller's own limit. */
	status = getrlimit(resource, limit);
	if (status != 0) {
		error = errno;
		return error;
	}

	/* The smaller of each. */
	if (limit->rlim_cur == RLIM_INFINITY || requested < (uint64_t)limit->rlim_cur)
		limit->rlim_cur = (rlim_t)requested;
	if (limit->rlim_max == RLIM_INFINITY || requested < (uint64_t)limit->rlim_max)
		limit->rlim_max = (rlim_t)requested;

	/* Succeeded: the limit to set. */
	return 0;
}

/*
 * Makes the pipe a child reports over, with the writing end above every
 * number the child's files take, so moving them there cannot close it.
 */
static int
os_child_status_pipe(
	int *read_end,
	int *write_end)
{
	int ends[2];
	int moved;
	int status;
	int error;

	/* A pipe that closes on execve. */
	status = pipe2(ends, O_CLOEXEC);
	if (status != 0) {
		error = errno;
		return error;
	}

	/* Moves the writing end out of the way of the child's numbers. */
	moved = fcntl(ends[1], F_DUPFD_CLOEXEC, OS_CHILD_ABOVE);
	if (moved < 0) {
		error = errno;
		(void)close(ends[0]);
		(void)close(ends[1]);
		return error;
	}

	/* Only the moved end stays. */
	(void)close(ends[1]);

	/* Succeeded: the two ends. */
	*read_end = ends[0];
	*write_end = moved;
	return 0;
}

/* Reads what the child reported; a child that failed is collected here. */
static int
os_child_status_read(
	int descriptor,
	pid_t pid)
{
	ssize_t got;
	pid_t ended;
	int reported;
	int error;

	/* Waits for the program to be reached (the end of the pipe) or for a report. */
	for (;;) {
		got = read(descriptor, &reported, sizeof(reported));
		if (got >= 0)
			break;
		error = errno;
		if (error != EINTR)
			break;
	}

	/*
	 * The pipe closed with nothing written: the program runs, or the child
	 * ended before it could report (collecting it tells which).
	 */
	if (got == 0)
		return 0;

	/* A whole report is the reason; anything else is a failure to read it. */
	if (got != (ssize_t)sizeof(reported)) {
		reported = EIO;
		(void)kill(pid, SIGKILL);
	}

	/* The child that did not start the program is collected. */
	do {
		ended = waitpid(pid, NULL, 0);
	} while (ended < 0 && errno == EINTR);

	/* Reports why the program was not started. */
	return reported;
}

/*
 * In the child: the signals reset, the files moved to their numbers, every
 * other one closed, the limits set, then the program with no environment.  Only calls that are
 * safe after a fork of a process with threads are made.
 */
static PORTABLE_NORETURN void
os_child_run(
	const struct wb_os_child_plan *plan,
	const struct os_child_limits *limits,
	int status)
{
	static char *environment[1];
	int high[WB_OS_CHILD_FILES_MAX];
	int used[WB_OS_CHILD_FILES_MAX];
	struct rlimit no_core;
	size_t index;
	int number;
	int result;
	int to;

	/* The program starts with the default signals, none blocked, as on zedBSD. */
	os_child_default_signals();

	/* Copies every source above the numbers to be filled, so filling one cannot lose another's source. */
	for (index = 0U; index < plan->file_count; index++) {
		high[index] = fcntl(plan->files[index].from, F_DUPFD_CLOEXEC, OS_CHILD_ABOVE);
		if (high[index] < 0)
			os_child_fail(status, errno);
	}

	/* Puts each file at its number, which dup2 leaves open across execve. */
	memset(used, 0, sizeof(used));
	for (index = 0U; index < plan->file_count; index++) {
		to = plan->files[index].to;
		result = dup2(high[index], to);
		if (result < 0)
			os_child_fail(status, errno);
		used[to] = 1;
	}

	/* Closes the numbers no file was given, then everything above but the report pipe. */
	for (number = 0; number < OS_CHILD_ABOVE; number++) {
		if (!used[number])
			(void)close(number);
	}

	/* The range below the report pipe. */
	if (status > OS_CHILD_ABOVE) {
		result = close_range((unsigned)OS_CHILD_ABOVE, (unsigned)status - 1U, 0);
		if (result != 0)
			os_child_fail(status, errno);
	}

	/* The range above it. */
	result = close_range((unsigned)status + 1U, ~0U, 0);
	if (result != 0)
		os_child_fail(status, errno);

	/* The limits; a limit that cannot be set means no child. */
	result = setrlimit(RLIMIT_AS, &limits->memory);
	if (result != 0)
		os_child_fail(status, errno);

	/* The processor time. */
	result = setrlimit(RLIMIT_CPU, &limits->cpu);
	if (result != 0)
		os_child_fail(status, errno);

	/* The size of a written file. */
	result = setrlimit(RLIMIT_FSIZE, &limits->write);
	if (result != 0)
		os_child_fail(status, errno);

	/* No core file, which would write out what the child was reading. */
	no_core.rlim_cur = 0;
	no_core.rlim_max = 0;
	result = setrlimit(RLIMIT_CORE, &no_core);
	if (result != 0)
		os_child_fail(status, errno);

	/* No new privileges from any program it runs; its own confinement needs this too. */
	result = prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
	if (result != 0)
		os_child_fail(status, errno);

	/* The program, with no environment. */
	(void)execve(plan->path, plan->argv, environment);
	os_child_fail(status, errno);
}

/*
 * In the child: gives every signal its default action, so no handler or
 * ignored signal of the caller stays, and blocks none.
 */
static void
os_child_default_signals(
	void)
{
	struct sigaction action;
	sigset_t none;
	int number;

	/* Each signal's default action (the few that cannot be set stay as they are, at their default). */
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_DFL;
	for (number = 1; number < NSIG; number++)
		(void)sigaction(number, &action, NULL);

	/* None blocked. */
	(void)sigemptyset(&none);
	(void)sigprocmask(SIG_SETMASK, &none, NULL);
}

/* In the child: reports why the program could not be started, and ends. */
static PORTABLE_NORETURN void
os_child_fail(
	int status,
	int error)
{
	ssize_t wrote;

	/* The reason, then the end; a report that cannot be written is read as a failure all the same. */
	wrote = write(status, &error, sizeof(error));
	(void)wrote;
	_exit(127);
}

#endif
