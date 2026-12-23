/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the letters x and e in the modes of fopen, fdopen, freopen
 * and popen, of popen in a process whose standard input or output is closed,
 * of what a command gets of the streams other calls of popen made, and of a
 * thread that is cancelled in pclose.
 *
 * The functions are cut out of src/libc/posix.c by
 * fopen-mode-host-test.sh and compiled here over the zedBSD stream structure
 * (src/libc/stdio-internal.h), with fclose, fflush and the lock of the
 * stream registry replaced by small stand-ins and the system calls taken from the host.  An
 * x makes a file and refuses one that is there (ISO C 7.21.5.3), and an e
 * sets FD_CLOEXEC.  It runs in a directory of its own.
 *
 * open, pipe, pipe2, calloc, kill, fork and fcntl go through functions of this file that
 * note what is asked for or fail when a check wants them to.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "stdio-internal.h"

#define FILE struct __stdio_file
#define fopen zed_fopen
#define fdopen zed_fdopen
#define freopen zed_freopen
#define popen zed_popen
#define pclose zed_pclose
#define fclose zed_fclose
#define fflush zed_fflush

/* How many checks failed. */
static int failures;

/* The flags of the last open. */
static int open_flags;

/* The flags of the last pipe, 0 for a pipe made without any. */
static int pipe_flags;

/* The two ends of the last pipe. */
static int pipe_ends[2];

/* Whether the next calloc fails, as it does when memory has run out. */
static int calloc_fails;

/* The error the next fclose reports after it has closed the stream, 0 for none. */
static int fclose_error;

/* The streams that are open, linked by registry_next. */
static FILE *stream_registry;

/*
 * What another thread would do at a moment popen or pclose leaves to it:
 * at_fork runs before the fork of popen, and at_unregister when a stream has
 * left the registry and is not closed yet.  Both are NULL but for a check.
 */
static void (*at_fork)(void);
static void (*at_unregister)(void);

/* The descriptor a command of another thread is checked to have not got, and whether it had it. */
static int hidden_descriptor;
static int hidden_seen;

FILE *fopen(const char *path, const char *mode);
FILE *fdopen(int descriptor, const char *mode);
FILE *freopen(const char *path, const char *mode, FILE *stream);
FILE *popen(const char *command, const char *mode);
int pclose(FILE *stream);
static int fclose(FILE *stream);
static int fflush(FILE *stream);
static void stream_register(FILE *stream);
static void stream_registry_acquire(void);
static void stream_registry_release(void);
static void stream_unregister_locked(FILE *stream);
static int stream_fd(FILE *stream);
static int noted_open(const char *path, int flags, ...);
static int noted_pipe2(int descriptors[2], int flags);
static void *failing_calloc(size_t count, size_t size);
static int noisy_kill(pid_t process, int signal_number);
static pid_t interrupted_fork(void);
static void check(const char *name, long got, long want);
static long try_open(const char *path, const char *mode);
static long marks_of(FILE *stream);
static long size_of(const char *path);
static void test_fopen(void);
static void test_fdopen(void);
static void test_freopen(void);
static void test_popen(void);
static void test_popen_closed(const char *mode, int input_closed, int output_closed);
static void check_popen_closed(const char *mode, int input_closed, int output_closed);
static void test_popen_failure(const char *mode);
static long command_has(const char *mode, int descriptor);
static void test_popen_others(void);
static void test_pclose_failure(void);
static void test_pclose_cancelled(void);
static void *close_command(void *argument);
static void look_at_pipe(void);
static void look_at_hidden(void);

/* The functions under test call the ones of this file. */
#define open noted_open
#define pipe2 noted_pipe2
#define pipe(descriptors) noted_pipe2(descriptors, 0)
#define calloc failing_calloc
#define kill noisy_kill
#define fork interrupted_fork

/* popen() waits through a function of posix.c which is not cut out here, so the host's waitpid() stands for it. */
#define __waitpid_nocancel waitpid

#include FUNCTIONS_INC

#undef open
#undef pipe2
#undef pipe
#undef calloc
#undef kill
#undef fork

/*
 * Runs the checks.
 */
int
main(void)
{
	static const char *const popen_modes[] = { "r", "w", "re", "we" };
	size_t index;

	test_fopen();
	test_fdopen();
	test_freopen();
	test_popen();

	/* popen with standard input, standard output, both and neither closed. */
	for (index = 0; index < sizeof(popen_modes) / sizeof(popen_modes[0]); index++) {
		test_popen_closed(popen_modes[index], 0, 0);
		test_popen_closed(popen_modes[index], 1, 0);
		test_popen_closed(popen_modes[index], 0, 1);
		test_popen_closed(popen_modes[index], 1, 1);
		test_popen_failure(popen_modes[index]);
	}

	/* What a command gets of the streams of others. */
	test_popen_others();

	/* A stream whose last data cannot be written. */
	test_pclose_failure();

	/* A thread cancelled while it waits for the command. */
	test_pclose_cancelled();

	/* Reports a check that failed. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Closes a stand-in stream and its descriptor. */
static int
fclose(
	FILE *stream)
{
	stream_unregister_locked(stream);

	/* Another thread may run a command before the descriptor is closed. */
	if (at_unregister != NULL)
		at_unregister();
	(void)close(stream_fd(stream));
	free(stream);

	/* Data the stream still held may have had nowhere to go. */
	if (fclose_error != 0) {
		errno = fclose_error;
		fclose_error = 0;
		return EOF;
	}

	/* Succeeded: the stream is closed. */
	return 0;
}

/* Flushes nothing: no check writes through a stream. */
static int
fflush(
	FILE *stream)
{
	(void)stream;
	return 0;
}

/* Puts a stream in the registry. */
static void
stream_register(
	FILE *stream)
{
	stream->registry_next = stream_registry;
	stream_registry = stream;
}

/* Stands in for the lock of the stream registry. */
static void
stream_registry_acquire(void)
{
}

/* Stands in for the unlock of the stream registry. */
static void
stream_registry_release(void)
{
}

/* Takes a stream out of the registry. */
static void
stream_unregister_locked(
	FILE *stream)
{
	FILE **link;

	/* Finds what leads to the stream. */
	for (link = &stream_registry; *link != NULL; link = &(*link)->registry_next) {
		if (*link == stream) {
			*link = stream->registry_next;
			return;
		}
	}
}

/* Reports the descriptor of a stream. */
static int
stream_fd(
	FILE *stream)
{
	return (int)(intptr_t)stream->context - 1;
}

/* Opens a file and notes the flags. */
static int
noted_open(
	const char *path,
	int flags,
	...)
{
	va_list arguments;
	mode_t mode;

	/* The mode comes along when a file may be made. */
	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = (mode_t)va_arg(arguments, unsigned);
		va_end(arguments);
	}

	/* The host opens it. */
	open_flags = flags;
	return open(path, flags, mode);
}

/* Makes a pipe and notes the flags and the two ends. */
static int
noted_pipe2(
	int descriptors[2],
	int flags)
{
	int error;

	/* The host makes it. */
	pipe_flags = flags;
	error = pipe2(descriptors, flags);
	pipe_ends[0] = descriptors[0];
	pipe_ends[1] = descriptors[1];
	return error;
}

/* Allocates memory, or fails when a check wants that. */
static void *
failing_calloc(
	size_t count,
	size_t size)
{
	/* There is no memory. */
	if (calloc_fails) {
		errno = ENOMEM;
		return NULL;
	}

	/* The host gives it. */
	return calloc(count, size);
}

/* Sends a signal, and leaves an error number behind as a failed one would. */
static int
noisy_kill(
	pid_t process,
	int signal_number)
{
	int error;

	error = kill(process, signal_number);
	errno = ESRCH;
	return error;
}

/* Forks, after what a check has another thread do first. */
static pid_t
interrupted_fork(void)
{
	/* The other thread acts. */
	if (at_fork != NULL)
		at_fork();

	/* The host forks. */
	return fork();
}

/* Records a check that got another value than it wants; standard output may be closed. */
static void
check(
	const char *name,
	long got,
	long want)
{
	/* Says what differs. */
	if (got != want) {
		fprintf(stderr, "FAIL: %s: got %ld, want %ld\n", name, got, want);
		failures++;
	}
}

/* Opens and closes a file; returns 0, or the error of an open that failed. */
static long
try_open(
	const char *path,
	const char *mode)
{
	FILE *stream;

	/* Reports why the file could not be opened. */
	errno = 0;
	stream = fopen(path, mode);
	if (stream == NULL)
		return errno;

	/* Succeeded: the file was opened. */
	fclose(stream);
	return 0;
}

/* Reports the descriptor flags of a stream, -1 for none, and closes it. */
static long
marks_of(
	FILE *stream)
{
	long marks;

	/* There may be no stream. */
	if (stream == NULL)
		return -1;

	/* Reads the flags. */
	marks = fcntl(stream_fd(stream), F_GETFD);
	fclose(stream);
	return marks;
}

/* Reports the size of a file, or -1 when it is not there. */
static long
size_of(
	const char *path)
{
	struct stat status;

	/* The file may not be there. */
	if (stat(path, &status) != 0)
		return -1;

	/* The size of the file. */
	return (long)status.st_size;
}

/* Checks the modes of fopen. */
static void
test_fopen(void)
{
	static const char *const exclusive[] = {
		"wx", "wbx", "w+x", "w+bx", "wb+x", "ax", "a+x"
	};
	char path[32];
	FILE *stream;
	int descriptor;
	size_t index;

	/* An x makes a file that is not there, and refuses it from then on. */
	for (index = 0; index < sizeof(exclusive) / sizeof(exclusive[0]); index++) {
		(void)snprintf(path, sizeof(path), "new-%u", (unsigned)index);
		(void)unlink(path);
		check(exclusive[index], try_open(path, exclusive[index]), 0);
		check(exclusive[index], size_of(path), 0);
		check(exclusive[index], try_open(path, exclusive[index]), EEXIST);
	}

	/* A file that was refused keeps what it holds. */
	descriptor = open("full", O_WRONLY | O_CREAT | O_TRUNC, 0600);
	check("three bytes", write(descriptor, "abc", 3), 3);
	close(descriptor);
	check("wx of a full file", try_open("full", "wx"), EEXIST);
	check("wx leaves the contents", size_of("full"), 3);

	/* A link to a file that is not there is something that is there. */
	(void)unlink("dangling");
	check("symlink", symlink("nosuch", "dangling"), 0);
	check("wx of a link", try_open("dangling", "wx"), EEXIST);
	check("wx of a link makes no file", size_of("nosuch"), -1);

	/* Without a file made, x says nothing. */
	check("rx", try_open("full", "rx"), 0);
	check("r+x", try_open("full", "r+x"), 0);
	check("rx of no file", try_open("nosuch", "rx"), ENOENT);

	/* An x allows writing, and reading with a +. */
	(void)unlink("access");
	stream = fopen("access", "w+x");
	check("w+x opens", stream != NULL, 1);
	if (stream != NULL) {
		check("w+x access", fcntl(stream_fd(stream), F_GETFL) & O_ACCMODE, O_RDWR);
		check("w+x stream mode", (long)stream->mode, 3);
		fclose(stream);
	}

	/* The mode still has to begin with a letter that says how to open. */
	check("x", try_open("full", "x"), EINVAL);
	check("xw", try_open("full", "xw"), EINVAL);

	/* An e sets the mark, and nothing else does. */
	check("re", marks_of(fopen("full", "re")), FD_CLOEXEC);
	check("a+e", marks_of(fopen("full", "a+e")), FD_CLOEXEC);
	check("rb", marks_of(fopen("full", "rb")), 0);

	/* Without O_CREAT, what O_EXCL does is not defined, so rx does not ask for it. */
	check("rx again", try_open("full", "rx"), 0);
	check("rx without O_EXCL", open_flags & O_EXCL, 0);
	check("r+xe again", try_open("full", "r+xe"), 0);
	check("r+xe without O_EXCL", open_flags & O_EXCL, 0);

	/* Without an x an existing file is used, and emptied by w. */
	check("a", try_open("full", "a"), 0);
	check("a keeps the contents", size_of("full"), 3);
	check("w", try_open("full", "w"), 0);
	check("w empties", size_of("full"), 0);
}

/* Checks the modes of fdopen. */
static void
test_fdopen(void)
{
	int descriptor;

	/* The mark is set by an e alone; an x is for a file that is made. */
	check("fdopen r", marks_of(fdopen(open("full", O_RDWR), "r")), 0);
	check("fdopen re", marks_of(fdopen(open("full", O_RDWR), "re")), FD_CLOEXEC);
	check("fdopen wx", marks_of(fdopen(open("full", O_RDWR), "wx")), 0);

	/* A mark that is there stays without an e. */
	check("fdopen r of a marked descriptor",
	      marks_of(fdopen(open("full", O_RDWR | O_CLOEXEC), "r")),
	      FD_CLOEXEC);

	/* A descriptor that is not open cannot be marked. */
	descriptor = open("full", O_RDWR);
	close(descriptor);
	errno = 0;
	check("fdopen re of a closed descriptor", marks_of(fdopen(descriptor, "re")), -1);
	check("its error", errno, EBADF);
}

/* Checks the modes of freopen. */
static void
test_freopen(void)
{
	FILE *stream;
	int descriptor;

	/* The mark is on the number the stream keeps. */
	stream = fopen("full", "r");
	descriptor = stream_fd(stream);
	stream = freopen("full", "re", stream);
	check("freopen keeps the number", stream_fd(stream), descriptor);
	check("freopen re", marks_of(stream), FD_CLOEXEC);

	/* The mark of the old file does not stay. */
	stream = freopen("full", "r", fopen("full", "re"));
	check("freopen r of a marked stream", marks_of(stream), 0);

	/* An x refuses a file that is there, and makes one that is not. */
	errno = 0;
	stream = freopen("full", "wx", fopen("full", "r"));
	check("freopen wx of a file", stream == NULL, 1);
	check("freopen wx error", errno, EEXIST);
	(void)unlink("reopened");
	check("freopen wx", marks_of(freopen("reopened", "wx", fopen("full", "r"))), 0);
	check("freopen wx makes the file", size_of("reopened"), 0);
}

/* Checks the modes of popen. */
static void
test_popen(void)
{
	static const char *const refused[] = {
		"", "x", "e", "rx", "r+", "rw", "er", "ree", "rex"
	};
	char byte;
	FILE *stream;
	pid_t child;
	int status;
	size_t index;

	/* Reads what the command writes through a marked descriptor. */
	stream = popen("printf Z", "re");
	check("popen re", stream != NULL, 1);
	if (stream != NULL) {
		child = stream->child_pid;
		check("popen re mark", fcntl(stream_fd(stream), F_GETFD), FD_CLOEXEC);
		check("popen re stream mode", (long)stream->mode, 1);
		byte = '\0';
		check("popen re reads", read(stream_fd(stream), &byte, 1), 1);
		check("popen re byte", byte, 'Z');
		fclose(stream);
		check("popen re ends", waitpid(child, &status, 0), child);
	}

	/* Writes what the command reads. */
	stream = popen("read word && [ \"$word\" = yes ]", "we");
	check("popen we", stream != NULL, 1);
	if (stream != NULL) {
		child = stream->child_pid;
		check("popen we mark", fcntl(stream_fd(stream), F_GETFD), FD_CLOEXEC);
		check("popen we stream mode", (long)stream->mode, 2);
		check("popen we writes", write(stream_fd(stream), "yes\n", 4), 4);
		fclose(stream);
		check("popen we ends", waitpid(child, &status, 0), child);
		check("popen we status", status, 0);
	}

	/* A plain mode sets no mark. */
	stream = popen("exit 0", "r");
	check("popen r", stream != NULL, 1);
	if (stream != NULL) {
		child = stream->child_pid;
		check("popen r mark", marks_of(stream), 0);
		check("popen r ends", waitpid(child, &status, 0), child);
	}

	/* Any other mode is refused. */
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		errno = 0;
		stream = popen("exit 0", refused[index]);
		check(refused[index], stream == NULL, 1);
		check(refused[index], errno, EINVAL);
	}
}

/* Runs the checks of popen with descriptors 0 and 1 closed or open, in a process of its own. */
static void
test_popen_closed(
	const char *mode,
	int input_closed,
	int output_closed)
{
	char name[64];
	pid_t child;
	int status;

	/* The child reports how many of its checks failed. */
	child = fork();
	if (child == 0) {
		failures = 0;
		check_popen_closed(mode, input_closed, output_closed);
		_exit(failures);
	}

	/* A child that ended in another way failed too. */
	(void)snprintf(name, sizeof(name), "popen %s, input %s, output %s", mode, input_closed ? "closed" : "open", output_closed ? "closed" : "open");
	status = -1;
	check(name, waitpid(child, &status, 0), child);
	check(name, status, 0);
}

/* Closes what is to be closed, and checks that the command and the stream reach each other. */
static void
check_popen_closed(
	const char *mode,
	int input_closed,
	int output_closed)
{
	const char *command;
	FILE *stream;
	pid_t child;
	int descriptor;
	int marked;
	int status;
	char byte;

	/* The command of a w reads a word, that of an r writes a byte. */
	command = "read word && [ \"$word\" = yes ]";
	if (mode[0] == 'r')
		command = "printf Z";
	marked = 0;
	if (mode[1] == 'e')
		marked = 1;

	/* The pipe takes the lowest numbers that are free. */
	if (input_closed)
		close(0);
	if (output_closed)
		close(1);
	stream = popen(command, mode);
	check("popen opens", stream != NULL, 1);
	if (stream == NULL)
		return;
	child = stream->child_pid;
	descriptor = stream_fd(stream);

	/* The pipe is marked from the start, and with an e the stream stays so. */
	check("the flags of the pipe", pipe_flags, O_CLOEXEC);
	check("the mark of the stream", fcntl(descriptor, F_GETFD), marked ? FD_CLOEXEC : 0);

	/* The other end is the command's alone. */
	errno = 0;
	check("the other end", fcntl(mode[0] == 'r' ? pipe_ends[1] : pipe_ends[0], F_GETFD), -1);
	check("the error of the other end", errno, EBADF);

	/* A command without its end of the pipe reads or writes nothing. */
	if (mode[0] == 'r') {
		byte = '\0';
		check("the command writes", read(descriptor, &byte, 1), 1);
		check("what it writes", byte, 'Z');
	} else {
		(void)signal(SIGPIPE, SIG_IGN);
		check("the command is written to", write(descriptor, "yes\n", 4), 4);
	}
	fclose(stream);
	status = -1;
	check("the command ends", waitpid(child, &status, 0), child);
	check("the status of the command", status, 0);
}

/* Checks that a popen that cannot make its stream leaves nothing behind. */
static void
test_popen_failure(
	const char *mode)
{
	FILE *stream;

	/* The memory runs out after the command was started. */
	calloc_fails = 1;
	errno = 0;
	stream = popen("read word", mode);
	calloc_fails = 0;
	check("popen without memory", stream == NULL, 1);
	check("its error", errno, ENOMEM);

	/* Both ends of the pipe are closed, and the command has been waited for. */
	check("its read end", fcntl(pipe_ends[0], F_GETFD), -1);
	check("its write end", fcntl(pipe_ends[1], F_GETFD), -1);
	check("its command", waitpid(-1, NULL, WNOHANG), -1);
}

/* Tells whether a command that popen starts has a descriptor: 1 or 0, or -1 when it cannot be told. */
static long
command_has(
	const char *mode,
	int descriptor)
{
	char command[64];
	FILE *stream;
	int status;

	/* The command ends with 0 when it has the descriptor. */
	(void)snprintf(command, sizeof(command), "[ -e /proc/self/fd/%d ]", descriptor);
	stream = popen(command, mode);
	if (stream == NULL)
		return -1;
	status = pclose(stream);
	if (!WIFEXITED(status))
		return -1;

	/* Succeeded: the command could look. */
	return WEXITSTATUS(status) == 0;
}

/* Checks what a command has of the streams of other calls of popen, and of other streams. */
static void
test_popen_others(void)
{
	FILE *first;
	FILE *second;
	FILE *plain;
	int first_descriptor;

	/* The command has a file of the caller, and neither stream of the calls before. */
	plain = fopen("full", "r");
	first = popen("cat >first", "w");
	second = popen("printf Z", "r");
	check("a stream that popen did not make", command_has("r", stream_fd(plain)), 1);
	check("the stream of the last call", command_has("r", stream_fd(second)), 0);
	check("the stream of the call before", command_has("r", stream_fd(first)), 0);
	check("the same for a w", command_has("w", stream_fd(first)), 0);

	/* The caller still has them, open to a program that it runs in another way. */
	check("the caller's stream", fcntl(stream_fd(first), F_GETFD), 0);

	/* The first command sees the end of its input though others were started after it. */
	check("writes to the first", write(stream_fd(first), "yes\n", 4), 4);
	check("pclose of the first", pclose(first), 0);
	check("what the first got", size_of("first"), 4);
	check("pclose of the second", pclose(second), 0);
	fclose(plain);

	/* A stream whose number is the one the next command's output takes. */
	first_descriptor = dup(1);
	close(1);
	first = popen("printf Z", "r");
	check("the stream is descriptor 1", stream_fd(first), 1);
	check("the next command's output", command_has("r", 1), 1);
	check("the caller's stream stays", fcntl(1, F_GETFD), 0);
	(void)pclose(first);
	(void)dup2(first_descriptor, 1);
	close(first_descriptor);

	/* A program another thread runs while popen makes its stream gets no end of the pipe. */
	hidden_seen = 0;
	at_fork = look_at_pipe;
	first = popen("exit 3", "r");
	at_fork = NULL;
	check("the pipe before the fork", hidden_seen, 0);
	check("its command's status", WEXITSTATUS(pclose(first)), 3);

	/* The same for a stream that pclose is about to close. */
	first = popen("read word", "w");
	hidden_descriptor = stream_fd(first);
	at_unregister = look_at_hidden;
	(void)pclose(first);
	check("the stream before the close", hidden_seen, 0);
}

/* Checks that pclose waits for the command when the stream could not be flushed. */
static void
test_pclose_failure(void)
{
	FILE *stream;
	int status;

	/* No other child is there, and the command makes a file before it ends. */
	stream = popen("cat >/dev/null; printf x >ended", "w");
	fclose_error = EPIPE;
	errno = 0;
	status = pclose(stream);
	check("pclose after a failed flush", status, -1);
	check("its error", errno, EPIPE);
	check("the command has ended", size_of("ended"), 1);
	check("no child is left", waitpid(-1, NULL, WNOHANG), -1);

	/* An error of the wait is reported too. */
	stream = popen("exit 0", "r");
	check("the command is waited for elsewhere", waitpid(stream->child_pid, NULL, 0) > 0, 1);
	errno = 0;
	status = pclose(stream);
	check("pclose of a command that is gone", status, -1);
	check("the error of the wait", errno, ECHILD);
}

/* Checks that a thread cancelled in pclose waits for the command first. */
static void
test_pclose_cancelled(void)
{
	pthread_t thread;
	FILE *stream;
	void *result;

	/* The command is still running when the thread that waits for it is cancelled. */
	stream = popen("sleep 1; exit 3", "w");
	check("a thread for pclose", pthread_create(&thread, NULL, close_command, stream), 0);
	usleep(300000);
	check("the cancellation", pthread_cancel(thread), 0);
	check("the end of the thread", pthread_join(thread, &result), 0);

	/* The cancellation waited for pclose, and nothing is left of the command. */
	check("the thread is cancelled after it", result == PTHREAD_CANCELED, 1);
	check("no child is left by it", waitpid(-1, NULL, 0), -1);
}

/* Closes the stream of a command, and then lets a cancellation in. */
static void *
close_command(
	void *argument)
{
	int status;

	/* The status of the command is that of pclose, cancelled or not. */
	status = pclose(argument);
	check("the status after a cancellation", WEXITSTATUS(status), 3);
	pthread_testcancel();
	return NULL;
}

/* Looks whether a program run now has an end of the last pipe. */
static void
look_at_pipe(void)
{
	/* Looks for each end. */
	hidden_descriptor = pipe_ends[0];
	look_at_hidden();
	hidden_descriptor = pipe_ends[1];
	look_at_hidden();
}

/* Looks whether a program run now has the descriptor to look for. */
static void
look_at_hidden(void)
{
	char command[64];
	int status;

	/* The host runs the program, once. */
	at_unregister = NULL;
	(void)snprintf(command, sizeof(command), "[ -e /proc/$$/fd/%d ]", hidden_descriptor);
	status = system(command);
	if (status == 0)
		hidden_seen = 1;
}
