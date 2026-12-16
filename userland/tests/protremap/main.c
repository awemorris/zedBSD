/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A protection round trip test: a range of pages that mprotect() made
 * inaccessible (PROT_NONE) and then readable and writable again must work
 * from user mode.  A load from it must return what was stored before, a
 * store to it must reach the memory the other users of the mapping see,
 * and neither may fault forever.
 *
 *   protremap [CASE ...]
 *
 * The cases, run in this order when none is named:
 *
 *   S1  one page of a MAP_SHARED file.
 *   S2  one page in the middle of 256 pages of a MAP_SHARED file; the
 *       pages next to it must keep their contents.
 *   S3  64 pages of a MAP_SHARED file, all of them in one round trip.
 *   S4  as S3 with 65 pages.
 *   S5  one page of MAP_SHARED | MAP_ANON; a fork child must see what the
 *       parent stored and the parent what the child stores.
 *   S6  one page of POSIX shared memory.
 *   K1  as S1, but the page is only moved through pipes by system calls
 *       after the round trip, never touched from user mode.
 *   P1  one page of private anonymous memory.
 *   P2  one page of a MAP_PRIVATE file; a store must not reach the file.
 *
 * Every case runs in a child process of its own, which a SIGALRM ends
 * after PR_CASE_SECONDS seconds with the exit status PR_EXIT_TIMEOUT: a
 * load or store that faults without ever finishing shows up as that
 * timeout.  The control process ends a child that ignores even that.
 *
 * Each case prints "PROTREMAP <case> PASS" or "PROTREMAP <case> FAIL
 * <reason>".  When every named case passed it prints "PROTREMAP ALL PASS"
 * and exits 0, else "PROTREMAP ALL FAIL" and exits 1.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* The size of a page the checks assume. */
#define PR_PAGE 4096U

/* The seconds a case may take before its child ends itself. */
#define PR_CASE_SECONDS 5U

/* The seconds the control process waits for a child before it kills it. */
#define PR_KILL_SECONDS 15U

/* The bytes a kernel copy moves through a pipe in case K1. */
#define PR_IO_BYTES 16U

/* The exit status of a case child, by what went wrong; zero is a pass. */
#define PR_EXIT_PASS 0
#define PR_EXIT_TIMEOUT 3
#define PR_EXIT_SETUP 10
#define PR_EXIT_PROTECT 11
#define PR_EXIT_LOAD 12
#define PR_EXIT_FILE 13
#define PR_EXIT_NEIGHBOR 14
#define PR_EXIT_COPY 15
#define PR_EXIT_SHARE 16
#define PR_EXIT_PRIVATE 17

/* The cases. */
enum pr_case {
	PR_CASE_S1,
	PR_CASE_S2,
	PR_CASE_S3,
	PR_CASE_S4,
	PR_CASE_S5,
	PR_CASE_S6,
	PR_CASE_K1,
	PR_CASE_P1,
	PR_CASE_P2,
	PR_CASE_COUNT
};

/* The names of the cases, in the order of enum pr_case. */
static const char *const pr_case_names[PR_CASE_COUNT] = {
	"S1", "S2", "S3", "S4", "S5", "S6", "K1", "P1", "P2"
};

/* Set by the control process's alarm when a child has not ended in time. */
static volatile sig_atomic_t pr_kill_due;

static void pr_timeout_handler(int signo);
static void pr_kill_handler(int signo);
static unsigned char pr_pattern(size_t index, unsigned salt);
static int pr_make_file(size_t pages, int *fd_out);
static void pr_store(unsigned char *base, size_t first, size_t count, unsigned salt);
static int pr_verify(const unsigned char *base, size_t first, size_t count, unsigned salt);
static int pr_verify_file(int fd, size_t first, size_t count, unsigned salt);
static int pr_round_trip(unsigned char *base, size_t first, size_t count);
static int pr_shared_file(size_t pages, size_t first, size_t count, int neighbors);
static int pr_run_s5(void);
static int pr_run_s6(void);
static int pr_run_k1(void);
static int pr_run_p1(void);
static int pr_run_p2(void);
static int pr_run_body(unsigned case_id);
static const char *pr_reason(int status);
static int pr_run_case(unsigned case_id);
static int pr_case_by_name(const char *text);

/*
 * Runs the named cases, or all of them, and reports.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned selected[PR_CASE_COUNT];
	unsigned count;
	unsigned index;
	int failed;
	int case_id;

	/* Reads the command line. */
	count = 0;
	for (index = 1; index < (unsigned)argc; index++) {
		case_id = pr_case_by_name(argv[index]);
		if (case_id < 0) {
			printf("PROTREMAP usage: protremap [S1 S2 S3 S4 S5 S6 K1 P1 P2]\n");
			return 2;
		}
		selected[count] = (unsigned)case_id;
		count++;
	}

	/* Without names, runs every case. */
	if (count == 0) {
		for (index = 0; index < PR_CASE_COUNT; index++)
			selected[index] = index;
		count = PR_CASE_COUNT;
	}

	/* Runs each case in a child of its own. */
	failed = 0;
	for (index = 0; index < count; index++)
		failed += pr_run_case(selected[index]);

	/* Reports the run. */
	if (failed != 0) {
		printf("PROTREMAP ALL FAIL %d cases\n", failed);
		return 1;
	}
	printf("PROTREMAP ALL PASS\n");

	/* Succeeded: every case passed. */
	return 0;
}

/* Ends a case child whose alarm went off: the load or store never finished. */
static void
pr_timeout_handler(
	int signo)
{
	static const char text[] = "PROTREMAP case timed out\n";

	(void)signo;

	/* Tells the log what happened, then ends the child. */
	(void)write(STDOUT_FILENO, text, sizeof(text) - 1U);
	_exit(PR_EXIT_TIMEOUT);
}

/* Notes that the control process's alarm went off while it waited for a child. */
static void
pr_kill_handler(
	int signo)
{
	(void)signo;

	pr_kill_due = 1;
}

/* The byte stored in a page: it differs from page to page and from one salt to the next, and is never zero. */
static unsigned char
pr_pattern(
	size_t index,
	unsigned salt)
{
	unsigned value;

	value = (unsigned)(index % 127U) * 2U + 1U + salt * 64U;

	return (unsigned char)(value | 1U);
}

/* Makes an unlinked file of pages whose first byte is the salt 0 pattern: 0 and the descriptor, or an errno. */
static int
pr_make_file(
	size_t pages,
	int *fd_out)
{
	static const char *const directories[2] = { "/var/tmp", "/tmp" };
	unsigned char page[PR_PAGE];
	char path[64];
	size_t index;
	unsigned which;
	ssize_t written;
	int fd;

	/* Opens a new file in the first directory that takes one. */
	fd = -1;
	for (which = 0; which < 2U && fd < 0; which++) {
		snprintf(path, sizeof(path), "%s/protremap-%ld", directories[which], (long)getpid());
		fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	}
	if (fd < 0)
		return errno;

	/* The file is only reached through the descriptor from here on. */
	(void)unlink(path);

	/* Fills every page, before anything maps the file. */
	memset(page, 0, sizeof(page));
	for (index = 0; index < pages; index++) {
		page[0] = pr_pattern(index, 0U);
		written = write(fd, page, sizeof(page));
		if (written != (ssize_t)sizeof(page)) {
			close(fd);
			return EIO;
		}
	}

	/* Handed to the caller. */
	*fd_out = fd;

	return 0;
}

/* Stores the salted pattern in the first byte of each page of a range. */
static void
pr_store(
	unsigned char *base,
	size_t first,
	size_t count,
	unsigned salt)
{
	volatile unsigned char *byte;
	size_t index;

	/* Stores one byte in each page. */
	for (index = first; index < first + count; index++) {
		byte = base + index * PR_PAGE;
		*byte = pr_pattern(index, salt);
	}
}

/* Loads the first byte of each page of a range and compares it with the salted pattern: 0 or PR_EXIT_LOAD. */
static int
pr_verify(
	const unsigned char *base,
	size_t first,
	size_t count,
	unsigned salt)
{
	const volatile unsigned char *byte;
	size_t index;
	unsigned char got;

	/* Loads one byte of each page. */
	for (index = first; index < first + count; index++) {
		byte = base + index * PR_PAGE;
		got = *byte;
		if (got != pr_pattern(index, salt))
			return PR_EXIT_LOAD;
	}

	/* Succeeded: every byte matches. */
	return 0;
}

/* Reads the first byte of each page of a range from the file and compares it with the salted pattern: 0 or PR_EXIT_FILE. */
static int
pr_verify_file(
	int fd,
	size_t first,
	size_t count,
	unsigned salt)
{
	size_t index;
	ssize_t got_bytes;
	unsigned char got;

	/* Reads one byte of each page through the descriptor. */
	for (index = first; index < first + count; index++) {
		got_bytes = pread(fd, &got, 1U, (off_t)(index * PR_PAGE));
		if (got_bytes != 1)
			return PR_EXIT_FILE;
		if (got != pr_pattern(index, salt))
			return PR_EXIT_FILE;
	}

	/* Succeeded: every byte matches. */
	return 0;
}

/* Makes a range inaccessible and then readable and writable again: 0 or PR_EXIT_PROTECT. */
static int
pr_round_trip(
	unsigned char *base,
	size_t first,
	size_t count)
{
	int error;

	/* Removes all access. */
	error = mprotect(base + first * PR_PAGE, count * PR_PAGE, PROT_NONE);
	if (error != 0)
		return PR_EXIT_PROTECT;

	/* Gives read and write access back. */
	error = mprotect(base + first * PR_PAGE, count * PR_PAGE, PROT_READ | PROT_WRITE);
	if (error != 0)
		return PR_EXIT_PROTECT;

	/* Succeeded: the range is as accessible as it was. */
	return 0;
}

/*
 * Runs the round trip on part of a shared file mapping.  Every page is
 * stored first, so the mapping has a page for each.  After the round trip
 * the range is loaded, stored again and checked through the file; with
 * neighbors, the page before and the page after must still hold their
 * first values.
 */
static int
pr_shared_file(
	size_t pages,
	size_t first,
	size_t count,
	int neighbors)
{
	unsigned char *base;
	int fd;
	int error;
	int status;

	/* Makes the file and maps it shared. */
	error = pr_make_file(pages, &fd);
	if (error != 0)
		return PR_EXIT_SETUP;
	base = mmap(NULL, pages * PR_PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (base == MAP_FAILED)
		return PR_EXIT_SETUP;

	/* Gives every page a first value from user mode. */
	pr_store(base, 0U, pages, 0U);

	/* Makes the range inaccessible and accessible again. */
	status = pr_round_trip(base, first, count);
	if (status != 0)
		return status;

	/* The range must still hold the first values. */
	status = pr_verify(base, first, count, 0U);
	if (status != 0)
		return status;

	/* Stores new values in the range. */
	pr_store(base, first, count, 1U);
	status = pr_verify(base, first, count, 1U);
	if (status != 0)
		return status;

	/* The file, which is what the mapping shares, must hold the new values. */
	status = pr_verify_file(fd, first, count, 1U);
	if (status != 0)
		return status;

	/* The pages around the range must be as they were. */
	if (neighbors) {
		status = pr_verify(base, first - 1U, 1U, 0U);
		if (status != 0)
			return PR_EXIT_NEIGHBOR;
		status = pr_verify(base, first + count, 1U, 0U);
		if (status != 0)
			return PR_EXIT_NEIGHBOR;
	}

	/* Succeeded: the range works. */
	return 0;
}

/* Case S5: shared anonymous memory, with a fork child that reads and writes it after the round trip. */
static int
pr_run_s5(void)
{
	unsigned char *base;
	pid_t child;
	pid_t reaped;
	int wait_status;
	int status;

	/* Maps one shared anonymous page. */
	base = mmap(NULL, PR_PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
	if (base == MAP_FAILED)
		return PR_EXIT_SETUP;

	/* Gives the page a value, makes it inaccessible and accessible again, and checks it. */
	pr_store(base, 0U, 1U, 0U);
	status = pr_round_trip(base, 0U, 1U);
	if (status != 0)
		return status;
	status = pr_verify(base, 0U, 1U, 0U);
	if (status != 0)
		return status;

	/* Stores a second value, which the child must see. */
	pr_store(base, 0U, 1U, 1U);
	child = fork();
	if (child < 0)
		return PR_EXIT_SETUP;
	if (child == 0) {
		/* The child checks the parent's value and stores its own. */
		alarm(2U);
		status = pr_verify(base, 0U, 1U, 1U);
		if (status != 0)
			_exit(PR_EXIT_SHARE);
		pr_store(base, 0U, 1U, 2U);
		_exit(0);
	}

	/* Waits for the child. */
	reaped = waitpid(child, &wait_status, 0);
	if (reaped != child)
		return PR_EXIT_SETUP;
	if (!WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0)
		return PR_EXIT_SHARE;

	/* The parent must see the child's store. */
	status = pr_verify(base, 0U, 1U, 2U);
	if (status != 0)
		return PR_EXIT_SHARE;

	/* Succeeded: both sides share the page. */
	return 0;
}

/* Case S6: POSIX shared memory. */
static int
pr_run_s6(void)
{
	char name[48];
	unsigned char *base;
	int fd;
	int error;
	int status;

	/* Makes the object and maps it. */
	snprintf(name, sizeof(name), "/protremap-%ld", (long)getpid());
	fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
	if (fd < 0)
		return PR_EXIT_SETUP;
	(void)shm_unlink(name);
	error = ftruncate(fd, (off_t)PR_PAGE);
	if (error != 0)
		return PR_EXIT_SETUP;
	base = mmap(NULL, PR_PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (base == MAP_FAILED)
		return PR_EXIT_SETUP;

	/* Gives the page a value, makes it inaccessible and accessible again, and checks it. */
	pr_store(base, 0U, 1U, 0U);
	status = pr_round_trip(base, 0U, 1U);
	if (status != 0)
		return status;
	status = pr_verify(base, 0U, 1U, 0U);
	if (status != 0)
		return status;

	/* A new value must stick. */
	pr_store(base, 0U, 1U, 1U);
	status = pr_verify(base, 0U, 1U, 1U);
	if (status != 0)
		return status;

	/* Succeeded: the page works. */
	return 0;
}

/* Case K1: after the round trip only system calls touch the page. */
static int
pr_run_k1(void)
{
	unsigned char buffer[PR_IO_BYTES];
	unsigned char *base;
	int fds[2];
	int fd;
	int error;
	int status;
	ssize_t moved;
	size_t index;

	/* Makes the file, maps it shared and gives the page a value. */
	error = pr_make_file(1U, &fd);
	if (error != 0)
		return PR_EXIT_SETUP;
	base = mmap(NULL, PR_PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (base == MAP_FAILED)
		return PR_EXIT_SETUP;
	error = pipe(fds);
	if (error != 0)
		return PR_EXIT_SETUP;
	pr_store(base, 0U, 1U, 0U);

	/* Makes the page inaccessible and accessible again. */
	status = pr_round_trip(base, 0U, 1U);
	if (status != 0)
		return status;

	/* A system call copies out of the page. */
	moved = write(fds[1], base, PR_IO_BYTES);
	if (moved != (ssize_t)PR_IO_BYTES)
		return PR_EXIT_COPY;
	moved = read(fds[0], buffer, PR_IO_BYTES);
	if (moved != (ssize_t)PR_IO_BYTES)
		return PR_EXIT_COPY;
	if (buffer[0] != pr_pattern(0U, 0U))
		return PR_EXIT_COPY;

	/* A system call copies into the page, and another copies it out again. */
	for (index = 0; index < PR_IO_BYTES; index++)
		buffer[index] = (unsigned char)(0x30U + index);
	moved = write(fds[1], buffer, PR_IO_BYTES);
	if (moved != (ssize_t)PR_IO_BYTES)
		return PR_EXIT_COPY;
	moved = read(fds[0], base + 64U, PR_IO_BYTES);
	if (moved != (ssize_t)PR_IO_BYTES)
		return PR_EXIT_COPY;
	memset(buffer, 0, sizeof(buffer));
	moved = write(fds[1], base + 64U, PR_IO_BYTES);
	if (moved != (ssize_t)PR_IO_BYTES)
		return PR_EXIT_COPY;
	moved = read(fds[0], buffer, PR_IO_BYTES);
	if (moved != (ssize_t)PR_IO_BYTES)
		return PR_EXIT_COPY;
	for (index = 0; index < PR_IO_BYTES; index++) {
		if (buffer[index] != (unsigned char)(0x30U + index))
			return PR_EXIT_COPY;
	}

	/* Succeeded: the copies work. */
	return 0;
}

/* Case P1: private anonymous memory. */
static int
pr_run_p1(void)
{
	unsigned char *base;
	int status;

	/* Maps one private anonymous page. */
	base = mmap(NULL, PR_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (base == MAP_FAILED)
		return PR_EXIT_SETUP;

	/* Gives the page a value, makes it inaccessible and accessible again, and checks it. */
	pr_store(base, 0U, 1U, 0U);
	status = pr_round_trip(base, 0U, 1U);
	if (status != 0)
		return status;
	status = pr_verify(base, 0U, 1U, 0U);
	if (status != 0)
		return status;

	/* A new value must stick. */
	pr_store(base, 0U, 1U, 1U);
	status = pr_verify(base, 0U, 1U, 1U);
	if (status != 0)
		return status;

	/* Succeeded: the page works. */
	return 0;
}

/* Case P2: a private file mapping, whose stores stay out of the file. */
static int
pr_run_p2(void)
{
	unsigned char *base;
	int fd;
	int error;
	int status;

	/* Makes the file and maps it private. */
	error = pr_make_file(1U, &fd);
	if (error != 0)
		return PR_EXIT_SETUP;
	base = mmap(NULL, PR_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
	if (base == MAP_FAILED)
		return PR_EXIT_SETUP;

	/* Reads the page, makes it inaccessible and accessible again, and checks it. */
	status = pr_verify(base, 0U, 1U, 0U);
	if (status != 0)
		return status;
	status = pr_round_trip(base, 0U, 1U);
	if (status != 0)
		return status;
	status = pr_verify(base, 0U, 1U, 0U);
	if (status != 0)
		return status;

	/* A store must be seen by the mapping and not by the file. */
	pr_store(base, 0U, 1U, 1U);
	status = pr_verify(base, 0U, 1U, 1U);
	if (status != 0)
		return status;
	status = pr_verify_file(fd, 0U, 1U, 0U);
	if (status != 0)
		return PR_EXIT_PRIVATE;

	/* Succeeded: the page works. */
	return 0;
}

/* Runs one case in the calling process: the exit status for the child. */
static int
pr_run_body(
	unsigned case_id)
{
	/* Picks the case. */
	switch (case_id) {
	case PR_CASE_S1:
		return pr_shared_file(1U, 0U, 1U, 0);
	case PR_CASE_S2:
		return pr_shared_file(256U, 100U, 1U, 1);
	case PR_CASE_S3:
		return pr_shared_file(64U, 0U, 64U, 0);
	case PR_CASE_S4:
		return pr_shared_file(65U, 0U, 65U, 0);
	case PR_CASE_S5:
		return pr_run_s5();
	case PR_CASE_S6:
		return pr_run_s6();
	case PR_CASE_K1:
		return pr_run_k1();
	case PR_CASE_P1:
		return pr_run_p1();
	case PR_CASE_P2:
		return pr_run_p2();
	default:
		break;
	}

	/* Not a case. */
	return PR_EXIT_SETUP;
}

/* Names what an exit status of a case child means. */
static const char *
pr_reason(
	int status)
{
	/* Picks the words. */
	switch (status) {
	case PR_EXIT_TIMEOUT:
		return "a load or store never finished";
	case PR_EXIT_SETUP:
		return "the setup failed";
	case PR_EXIT_PROTECT:
		return "mprotect failed";
	case PR_EXIT_LOAD:
		return "a load returned the wrong value";
	case PR_EXIT_FILE:
		return "the file does not hold the stored value";
	case PR_EXIT_NEIGHBOR:
		return "a page next to the range changed";
	case PR_EXIT_COPY:
		return "a system call copy failed";
	case PR_EXIT_SHARE:
		return "the sharing process did not see the value";
	case PR_EXIT_PRIVATE:
		return "a private store reached the file";
	default:
		break;
	}

	/* Anything else. */
	return "unexpected exit status";
}

/* Runs one case in a child and reports it: 0 for a pass, 1 for a failure. */
static int
pr_run_case(
	unsigned case_id)
{
	struct sigaction action;
	pid_t child;
	pid_t reaped;
	int wait_status;
	int status;

	/* A child that cannot end by itself is killed after this long. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = pr_kill_handler;
	sigemptyset(&action.sa_mask);
	(void)sigaction(SIGALRM, &action, NULL);
	pr_kill_due = 0;

	/* Starts the child. */
	fflush(stdout);
	child = fork();
	if (child < 0) {
		printf("PROTREMAP %s FAIL fork failed\n", pr_case_names[case_id]);
		return 1;
	}
	if (child == 0) {
		/* The child ends itself when a load or store never finishes. */
		memset(&action, 0, sizeof(action));
		action.sa_handler = pr_timeout_handler;
		sigemptyset(&action.sa_mask);
		(void)sigaction(SIGALRM, &action, NULL);
		alarm(PR_CASE_SECONDS);
		status = pr_run_body(case_id);
		_exit(status);
	}

	/* Waits for the child, and kills it when it does not end. */
	alarm(PR_KILL_SECONDS);
	do {
		reaped = waitpid(child, &wait_status, 0);
		if (reaped < 0 && errno == EINTR && pr_kill_due) {
			(void)kill(child, SIGKILL);
			pr_kill_due = 0;
		}
	} while (reaped < 0 && errno == EINTR);
	alarm(0);
	if (reaped != child) {
		printf("PROTREMAP %s FAIL waitpid failed\n", pr_case_names[case_id]);
		return 1;
	}

	/* A child that was killed or stopped by a signal did not finish. */
	if (!WIFEXITED(wait_status)) {
		printf("PROTREMAP %s FAIL the child was ended by signal %d\n",
		    pr_case_names[case_id], WIFSIGNALED(wait_status) ? WTERMSIG(wait_status) : 0);
		return 1;
	}

	/* Reports the child's exit status. */
	status = WEXITSTATUS(wait_status);
	if (status != 0) {
		printf("PROTREMAP %s FAIL %s (status %d)\n", pr_case_names[case_id], pr_reason(status), status);
		return 1;
	}
	printf("PROTREMAP %s PASS\n", pr_case_names[case_id]);

	/* Succeeded: the case passed. */
	return 0;
}

/* Reads a case name: the case or -1. */
static int
pr_case_by_name(
	const char *text)
{
	unsigned index;

	/* Looks the name up. */
	for (index = 0; index < PR_CASE_COUNT; index++) {
		if (strcmp(text, pr_case_names[index]) == 0)
			return (int)index;
	}

	/* Not a case. */
	return -1;
}
