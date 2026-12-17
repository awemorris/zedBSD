/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The POSIX error number probe: calls the system interfaces whose failures
 * POSIX names with a specific error number, and says whether the number
 * that came back is the one the standard requires.
 *
 *   posix-errno [pio|mprotect|socket|sigaltstack|mmap|fd|ids]
 *
 * With no argument it runs every group.  Each case prints one line,
 * "POSIXERRNO name PASS", "POSIXERRNO name FAIL detail" or
 * "POSIXERRNO name SKIP reason", and the last line is "POSIXERRNO PASS",
 * "POSIXERRNO PASS skipped=N" when N cases were skipped and so not checked,
 * or "POSIXERRNO FAIL".  The status is 0 when no case failed and 1
 * otherwise.  The ids group changes the credentials of a forked child and
 * needs the superuser; without it the whole run skips those cases, and a run
 * that names the group fails.
 *
 * The numbers expected are the ones the standard gives:
 *   pread, pwrite on a file that cannot seek      ESPIPE
 *   pread on a directory                          EISDIR
 *   pwrite on a file not open for writing         EBADF
 *   mprotect on a range that is not all mapped    ENOMEM
 *   mprotect on an address not a page boundary    EINVAL
 *   a socket call on a file that is no socket     ENOTSOCK
 *   sigaltstack with a stack that is too small    ENOMEM
 *   mmap of a file that cannot be mapped          ENODEV
 *   mmap of a regular file not open for reading   EACCES
 *   fchmod, fchown, futimens on a bad descriptor  EBADF
 * and for setreuid and setregid, the saved identity that follows the
 * effective one when the real one is set or the effective one is set to
 * something other than the real one, and EPERM, with the identities left as
 * they were, for a caller without privilege that names an identity it may not
 * take.  A character device that can seek, such as /dev/null, is not a file
 * that cannot seek: pread on it must not fail with ESPIPE.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

/* How many pages the mapping cases map. */
#define PROBE_PAGES 3UL

/* The identities the credential cases pass to the calls. */
#define PROBE_SAVED 777U
#define PROBE_OTHER 1000U
#define PROBE_REAL 500U

/*
 * How many cases have failed.  The status of the program is decided from it
 * at the end.
 */
static int failures;

/*
 * How many cases were skipped for want of what they need.  A run that skipped
 * a case has not checked it, and says so on its last line.
 */
static int skipped;

/*
 * The size of a page, which the mapping cases step by.  It is read once at
 * the start of the run.
 */
static unsigned long probe_page;

/*
 * The stack the sigaltstack cases offer, large enough for any size they ask
 * for.
 */
static char alternate_stack[2U * 8192U];

static void report(const char *name, int ok, const char *detail);
static void report_errno(const char *name, long result, int expected);
static void make_temp_path(char *path, size_t length, const char *tag);
static int open_regular_file(char *path, size_t length, const char *tag, int flags);
static void run_pio(void);
static void run_mprotect(void);
static void run_socket(void);
static void run_sigaltstack(void);
static void run_mmap(void);
static void run_fd(void);
static void run_ids(int named);
static void case_pio_pipe(void);
static void case_pio_fifo(void);
static void case_pio_socket(void);
static void case_pio_regular(void);
static void case_pio_directory(void);
static void case_pio_readonly(void);
static void case_pio_device(void);
static void case_mprotect_hole(void);
static void case_mprotect_unmapped(void);
static void case_mprotect_unaligned(void);
static void case_mprotect_low(void);
static void case_mprotect_high(void);
static void case_mprotect_plain(void);
static void case_socket_calls(void);
static void case_sigaltstack_small(void);
static void case_sigaltstack_flags(void);
static void case_sigaltstack_good(void);
static void case_mmap_pipe(void);
static void case_mmap_directory(void);
static void case_mmap_socket(void);
static void case_mmap_unreadable(void);
static void case_mmap_device(void);
static void case_fd_negative(void);
static void case_fd_closed(void);
static void case_ids_user(const char *name, uid_t real, uid_t effective, uid_t want_real, uid_t want_effective, uid_t want_saved);
static void case_ids_group(const char *name, gid_t real, gid_t effective, gid_t want_real, gid_t want_effective, gid_t want_saved);
static void case_unprivileged(const char *name, int group, unsigned long target, int want_errno, unsigned long want_real, unsigned long want_effective, unsigned long want_saved);
static int child_unprivileged(int group, unsigned long target, int want_errno, unsigned long want_real, unsigned long want_effective, unsigned long want_saved);
static int child_user(uid_t real, uid_t effective, uid_t want_real, uid_t want_effective, uid_t want_saved);
static int child_group(gid_t real, gid_t effective, gid_t want_real, gid_t want_effective, gid_t want_saved);
static int wait_child(pid_t child);

/* Runs the groups the command line names, or all of them. */
int
main(
	int argc,
	char **argv)
{
	const char *group;

	/* The group named on the command line, or none for every group. */
	group = NULL;
	if (argc > 1)
		group = argv[1];

	/* The mapping cases step by the size of a page. */
	probe_page = (unsigned long)sysconf(_SC_PAGESIZE);

	/* Runs the groups. */
	if (group == NULL || strcmp(group, "pio") == 0)
		run_pio();
	if (group == NULL || strcmp(group, "mprotect") == 0)
		run_mprotect();
	if (group == NULL || strcmp(group, "socket") == 0)
		run_socket();
	if (group == NULL || strcmp(group, "sigaltstack") == 0)
		run_sigaltstack();
	if (group == NULL || strcmp(group, "mmap") == 0)
		run_mmap();
	if (group == NULL || strcmp(group, "fd") == 0)
		run_fd();
	if (group == NULL || strcmp(group, "ids") == 0)
		run_ids(group != NULL);

	/* Sums the cases up. */
	if (failures != 0) {
		printf("POSIXERRNO FAIL\n");
		return 1;
	}

	/* Succeeded: no case failed, but a skipped case was not checked. */
	if (skipped != 0) {
		printf("POSIXERRNO PASS skipped=%d\n", skipped);
		return 0;
	}
	printf("POSIXERRNO PASS\n");
	return 0;
}

/* Prints the outcome of one case and counts a failure. */
static void
report(
	const char *name,
	int ok,
	const char *detail)
{
	if (ok) {
		printf("POSIXERRNO %s PASS\n", name);
		fflush(stdout);
		return;
	}

	/* Names what came back instead. */
	printf("POSIXERRNO %s FAIL %s\n", name, detail);
	fflush(stdout);
	failures++;
}

/* Reports a call that must fail with one error number. */
static void
report_errno(
	const char *name,
	long result,
	int expected)
{
	char detail[96];
	int saved;

	/* The error number is read before anything else can change it. */
	saved = errno;
	if (result == -1 && saved == expected) {
		report(name, 1, "");
		return;
	}

	/* Says what the call returned and which number came with it. */
	snprintf(detail, sizeof(detail), "returned %ld errno %d (%s), wanted errno %d (%s)",
	    result, saved, strerror(saved), expected, strerror(expected));
	report(name, 0, detail);
}

/* Makes a name for a scratch file that no other run shares. */
static void
make_temp_path(
	char *path,
	size_t length,
	const char *tag)
{
	snprintf(path, length, "/tmp/posix-errno-%ld-%s", (long)getpid(), tag);
}

/* Creates a scratch regular file, opens it with the flags and returns the descriptor. */
static int
open_regular_file(
	char *path,
	size_t length,
	const char *tag,
	int flags)
{
	int descriptor;

	/* Creates the file empty so that it can be opened any way round. */
	make_temp_path(path, length, tag);
	descriptor = open(path, O_CREAT | O_TRUNC | O_RDWR, 0600);
	if (descriptor < 0)
		return -1;
	close(descriptor);

	/* Opens it the way the case needs. */
	descriptor = open(path, flags);
	return descriptor;
}

/* Runs the pread and pwrite cases. */
static void
run_pio(void)
{
	case_pio_pipe();
	case_pio_fifo();
	case_pio_socket();
	case_pio_regular();
	case_pio_directory();
	case_pio_readonly();
	case_pio_device();
}

/* Runs the mprotect cases. */
static void
run_mprotect(void)
{
	case_mprotect_hole();
	case_mprotect_unmapped();
	case_mprotect_unaligned();
	case_mprotect_low();
	case_mprotect_high();
	case_mprotect_plain();
}

/* Runs the socket cases. */
static void
run_socket(void)
{
	case_socket_calls();
}

/* Runs the sigaltstack cases. */
static void
run_sigaltstack(void)
{
	case_sigaltstack_small();
	case_sigaltstack_flags();
	case_sigaltstack_good();
}

/* Runs the mmap cases. */
static void
run_mmap(void)
{
	case_mmap_pipe();
	case_mmap_directory();
	case_mmap_socket();
	case_mmap_unreadable();
	case_mmap_device();
}

/* Runs the descriptor cases. */
static void
run_fd(void)
{
	case_fd_negative();
	case_fd_closed();
}

/* Runs the credential cases; named says the run asked for this group by name. */
static void
run_ids(
	int named)
{
	/* Changing credentials needs the superuser. */
	if (geteuid() != 0) {
		if (named) {
			report("setreuid", 0, "the superuser is needed to change credentials");
			report("setregid", 0, "the superuser is needed to change credentials");
			return;
		}
		printf("POSIXERRNO setreuid SKIP not the superuser\n");
		printf("POSIXERRNO setregid SKIP not the superuser\n");
		fflush(stdout);
		skipped += 2;
		return;
	}

	/* Setting only the effective identity makes it the saved one. */
	case_ids_user("setreuid-effective", (uid_t)-1, PROBE_OTHER, 0, PROBE_OTHER, PROBE_OTHER);

	/* Setting only the real identity makes the unchanged effective identity the saved one. */
	case_ids_user("setreuid-real", PROBE_REAL, (uid_t)-1, PROBE_REAL, 0, 0);

	/* Setting the effective identity to the real one, alone, leaves the saved one. */
	case_ids_user("setreuid-same", (uid_t)-1, 0, 0, 0, PROBE_SAVED);

	/* Setting both makes the new effective identity the saved one. */
	case_ids_user("setreuid-both", PROBE_REAL, PROBE_OTHER, PROBE_REAL, PROBE_OTHER, PROBE_OTHER);

	/* The same four for the group identities. */
	case_ids_group("setregid-effective", (gid_t)-1, PROBE_OTHER, 0, PROBE_OTHER, PROBE_OTHER);
	case_ids_group("setregid-real", PROBE_REAL, (gid_t)-1, PROBE_REAL, 0, 0);
	case_ids_group("setregid-same", (gid_t)-1, 0, 0, 0, PROBE_SAVED);
	case_ids_group("setregid-both", PROBE_REAL, PROBE_OTHER, PROBE_REAL, PROBE_OTHER, PROBE_OTHER);

	/*
	 * A caller without privilege may take the saved identity as its
	 * effective one, and nothing else.  Both ends start from real and
	 * effective 1000 and saved 0.
	 */
	case_unprivileged("setreuid-saved", 0, 0, 0, PROBE_OTHER, 0, 0);
	case_unprivileged("setreuid-refused", 0, 2000, EPERM, PROBE_OTHER, PROBE_OTHER, 0);
	case_unprivileged("setregid-saved", 1, 0, 0, PROBE_OTHER, 0, 0);
	case_unprivileged("setregid-refused", 1, 2000, EPERM, PROBE_OTHER, PROBE_OTHER, 0);
}

/* A pipe has no position: pread and pwrite fail with ESPIPE. */
static void
case_pio_pipe(void)
{
	int fds[2];
	char byte;
	ssize_t result;

	if (pipe(fds) != 0) {
		report("pio-pipe", 0, "pipe failed");
		return;
	}

	/* Reads at an offset from the read end. */
	byte = 'x';
	result = pread(fds[0], &byte, 1, 0);
	report_errno("pread-pipe", (long)result, ESPIPE);

	/* Writes at an offset to the write end. */
	result = pwrite(fds[1], &byte, 1, 0);
	report_errno("pwrite-pipe", (long)result, ESPIPE);

	close(fds[0]);
	close(fds[1]);
}

/* A FIFO has no position either. */
static void
case_pio_fifo(void)
{
	char path[128];
	int descriptor;
	char byte;
	ssize_t result;

	/* Opens both ends at once without blocking. */
	make_temp_path(path, sizeof(path), "fifo");
	unlink(path);
	if (mkfifo(path, 0600) != 0) {
		report("pio-fifo", 0, "mkfifo failed");
		return;
	}
	descriptor = open(path, O_RDWR | O_NONBLOCK);
	if (descriptor < 0) {
		report("pio-fifo", 0, "open failed");
		unlink(path);
		return;
	}

	byte = 'x';
	result = pread(descriptor, &byte, 1, 0);
	report_errno("pread-fifo", (long)result, ESPIPE);
	result = pwrite(descriptor, &byte, 1, 0);
	report_errno("pwrite-fifo", (long)result, ESPIPE);

	close(descriptor);
	unlink(path);
}

/* A socket has no position either. */
static void
case_pio_socket(void)
{
	int fds[2];
	char byte;
	ssize_t result;

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
		report("pio-socket", 0, "socketpair failed");
		return;
	}

	byte = 'x';
	result = pread(fds[0], &byte, 1, 0);
	report_errno("pread-socket", (long)result, ESPIPE);
	result = pwrite(fds[0], &byte, 1, 0);
	report_errno("pwrite-socket", (long)result, ESPIPE);

	close(fds[0]);
	close(fds[1]);
}

/* A directory reads with EISDIR, not ESPIPE: it is a file that can seek. */
static void
case_pio_directory(void)
{
	int descriptor;
	char byte;
	ssize_t result;

	descriptor = open("/", O_RDONLY);
	if (descriptor < 0) {
		report("pio-directory", 0, "open failed");
		return;
	}

	result = pread(descriptor, &byte, 1, 0);
	report_errno("pread-directory", (long)result, EISDIR);

	close(descriptor);
}

/* A regular file not open for writing refuses pwrite with EBADF. */
static void
case_pio_readonly(void)
{
	char path[128];
	int descriptor;
	char byte;
	ssize_t result;

	descriptor = open_regular_file(path, sizeof(path), "ro", O_RDONLY);
	if (descriptor < 0) {
		report("pio-readonly", 0, "open failed");
		return;
	}

	byte = 'x';
	result = pwrite(descriptor, &byte, 1, 0);
	report_errno("pwrite-readonly", (long)result, EBADF);

	close(descriptor);
	unlink(path);
}

/* A device that seeks is not a file that cannot: pread on it must not say ESPIPE. */
static void
case_pio_device(void)
{
	int descriptor;
	char byte;
	ssize_t result;
	int saved;

	descriptor = open("/dev/null", O_RDWR);
	if (descriptor < 0) {
		report("pio-device", 0, "open failed");
		return;
	}

	/* Whatever else the device does with the call, it is not ESPIPE. */
	result = pread(descriptor, &byte, 1, 0);
	saved = errno;
	report("pread-device-not-espipe",
	    !(result == -1 && saved == ESPIPE),
	    "pread on a device that can seek failed with ESPIPE");

	close(descriptor);
}

/* A regular file still reads and writes at an offset. */
static void
case_pio_regular(void)
{
	char path[128];
	int descriptor;
	char byte;
	ssize_t written;
	ssize_t got;

	descriptor = open_regular_file(path, sizeof(path), "reg", O_RDWR);
	if (descriptor < 0) {
		report("pio-regular", 0, "open failed");
		return;
	}

	/* Writes a byte at offset 5 and reads it back from there. */
	byte = 'q';
	written = pwrite(descriptor, &byte, 1, 5);
	byte = 0;
	got = pread(descriptor, &byte, 1, 5);
	report("pio-regular", written == 1 && got == 1 && byte == 'q', "positional transfer broke");

	close(descriptor);
	unlink(path);
}

/* A range with an unmapped page in the middle is ENOMEM. */
static void
case_mprotect_hole(void)
{
	char *base;
	int result;

	base = mmap(NULL, PROBE_PAGES * probe_page, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (base == MAP_FAILED) {
		report("mprotect-hole", 0, "mmap failed");
		return;
	}

	/* Unmaps the middle page, leaving a page on either side. */
	if (munmap(base + probe_page, probe_page) != 0) {
		report("mprotect-hole", 0, "munmap failed");
		return;
	}

	/* The range over the hole, and the range that runs into it. */
	result = mprotect(base, PROBE_PAGES * probe_page, PROT_READ);
	report_errno("mprotect-hole", result, ENOMEM);
	result = mprotect(base, 2UL * probe_page, PROT_READ);
	report_errno("mprotect-hole-end", result, ENOMEM);

	munmap(base, probe_page);
	munmap(base + 2UL * probe_page, probe_page);
}

/* A range nothing maps is ENOMEM. */
static void
case_mprotect_unmapped(void)
{
	char *base;
	int result;

	base = mmap(NULL, PROBE_PAGES * probe_page, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (base == MAP_FAILED) {
		report("mprotect-unmapped", 0, "mmap failed");
		return;
	}
	if (munmap(base, PROBE_PAGES * probe_page) != 0) {
		report("mprotect-unmapped", 0, "munmap failed");
		return;
	}

	result = mprotect(base, probe_page, PROT_READ);
	report_errno("mprotect-unmapped", result, ENOMEM);
}

/* An address that is not on a page boundary is EINVAL. */
static void
case_mprotect_unaligned(void)
{
	char *base;
	int result;

	base = mmap(NULL, PROBE_PAGES * probe_page, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (base == MAP_FAILED) {
		report("mprotect-unaligned", 0, "mmap failed");
		return;
	}

	result = mprotect(base + 1, probe_page, PROT_READ);
	report_errno("mprotect-unaligned", result, EINVAL);

	munmap(base, PROBE_PAGES * probe_page);
}

/* A page-aligned range below the user address space is ENOMEM. */
static void
case_mprotect_low(void)
{
	int result;

	result = mprotect((void *)0, probe_page, PROT_READ);
	report_errno("mprotect-low", result, ENOMEM);
}

/* A page-aligned range above the user address space is ENOMEM. */
static void
case_mprotect_high(void)
{
	int result;

	/* The last page of the whole address space is above any user limit. */
	result = mprotect((void *)(~(uintptr_t)(probe_page - 1UL)), probe_page, PROT_READ);
	report_errno("mprotect-high", result, ENOMEM);
}

/* A range that is mapped still changes protection. */
static void
case_mprotect_plain(void)
{
	char *base;
	int result;

	base = mmap(NULL, PROBE_PAGES * probe_page, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (base == MAP_FAILED) {
		report("mprotect-plain", 0, "mmap failed");
		return;
	}

	result = mprotect(base, PROBE_PAGES * probe_page, PROT_READ);
	report("mprotect-plain", result == 0, "mprotect of a mapped range failed");

	munmap(base, PROBE_PAGES * probe_page);
}

/* Every socket call on a regular file is ENOTSOCK, and on a closed descriptor EBADF. */
static void
case_socket_calls(void)
{
	char path[128];
	int regular;
	int closed;
	int wanted;
	socklen_t option_length;
	struct sockaddr_un address;
	socklen_t address_length;
	struct msghdr message;
	struct iovec vector;
	char buffer[8];
	int pass;
	int option_value;
	int descriptor;
	char label[48];
	long result;
	const char *which;

	regular = open_regular_file(path, sizeof(path), "sock", O_RDWR);
	if (regular < 0) {
		report("socket-setup", 0, "open failed");
		return;
	}
	closed = dup(regular);
	close(closed);

	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	strcpy(address.sun_path, "/tmp/posix-errno-none");
	memset(&vector, 0, sizeof(vector));
	vector.iov_base = buffer;
	vector.iov_len = 1;
	memset(&message, 0, sizeof(message));
	message.msg_iov = &vector;
	message.msg_iovlen = 1;
	memset(buffer, 'x', sizeof(buffer));
	option_value = 1;

	/* Pass 0 asks on the regular file, pass 1 on the closed descriptor. */
	for (pass = 0; pass < 2; pass++) {
		if (pass == 0) {
			descriptor = regular;
			which = "notsock";
		} else {
			descriptor = closed;
			which = "badf";
		}

		/* The error the pass wants. */
		wanted = (pass == 0) ? ENOTSOCK : EBADF;

		snprintf(label, sizeof(label), "socket-bind-%s", which);
		result = bind(descriptor, (struct sockaddr *)&address, sizeof(address));
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-connect-%s", which);
		result = connect(descriptor, (struct sockaddr *)&address, sizeof(address));
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-listen-%s", which);
		result = listen(descriptor, 1);
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-accept-%s", which);
		result = accept(descriptor, NULL, NULL);
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-getsockopt-%s", which);
		option_length = sizeof(int);
		result = getsockopt(descriptor, SOL_SOCKET, SO_TYPE, &option_value, &option_length);
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-setsockopt-%s", which);
		result = setsockopt(descriptor, SOL_SOCKET, SO_REUSEADDR, &option_value, sizeof(option_value));
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-shutdown-%s", which);
		result = shutdown(descriptor, SHUT_RDWR);
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-send-%s", which);
		result = send(descriptor, buffer, 1, 0);
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-recv-%s", which);
		result = recv(descriptor, buffer, 1, 0);
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-sendto-%s", which);
		result = sendto(descriptor, buffer, 1, 0, (struct sockaddr *)&address, sizeof(address));
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-recvfrom-%s", which);
		address_length = sizeof(address);
		result = recvfrom(descriptor, buffer, 1, 0, (struct sockaddr *)&address, &address_length);
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-sendmsg-%s", which);
		result = sendmsg(descriptor, &message, 0);
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-recvmsg-%s", which);
		result = recvmsg(descriptor, &message, 0);
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-getsockname-%s", which);
		address_length = sizeof(address);
		result = getsockname(descriptor, (struct sockaddr *)&address, &address_length);
		report_errno(label, result, wanted);

		snprintf(label, sizeof(label), "socket-getpeername-%s", which);
		address_length = sizeof(address);
		result = getpeername(descriptor, (struct sockaddr *)&address, &address_length);
		report_errno(label, result, wanted);
	}

	close(regular);
	unlink(path);
}

/* A stack smaller than the minimum is ENOMEM. */
static void
case_sigaltstack_small(void)
{
	stack_t request;
	int result;

	request.ss_sp = alternate_stack;
	request.ss_size = MINSIGSTKSZ - 1U;
	request.ss_flags = 0;
	result = sigaltstack(&request, NULL);
	report_errno("sigaltstack-small", result, ENOMEM);
}

/* A flag other than SS_DISABLE is EINVAL. */
static void
case_sigaltstack_flags(void)
{
	stack_t request;
	int result;

	request.ss_sp = alternate_stack;
	request.ss_size = sizeof(alternate_stack);
	request.ss_flags = SS_ONSTACK;
	result = sigaltstack(&request, NULL);
	report_errno("sigaltstack-flags", result, EINVAL);
}

/* A stack of the minimum size installs, and then is disabled again. */
static void
case_sigaltstack_good(void)
{
	stack_t request;
	stack_t current;
	int installed;
	int disabled;

	request.ss_sp = alternate_stack;
	request.ss_size = MINSIGSTKSZ;
	request.ss_flags = 0;
	installed = sigaltstack(&request, NULL);

	/* Reads it back, then turns it off. */
	memset(&current, 0, sizeof(current));
	if (installed == 0)
		installed = sigaltstack(NULL, &current);
	request.ss_sp = NULL;
	request.ss_size = 0;
	request.ss_flags = SS_DISABLE;
	disabled = sigaltstack(&request, NULL);

	report("sigaltstack-good",
	    installed == 0 && disabled == 0 &&
	    current.ss_sp == (void *)alternate_stack &&
	    current.ss_size == MINSIGSTKSZ,
	    "the stack did not install or read back");
}

/* A pipe cannot be mapped. */
static void
case_mmap_pipe(void)
{
	int fds[2];
	void *result;

	if (pipe(fds) != 0) {
		report("mmap-pipe", 0, "pipe failed");
		return;
	}

	result = mmap(NULL, probe_page, PROT_READ, MAP_PRIVATE, fds[0], 0);
	report_errno("mmap-pipe", (result == MAP_FAILED) ? -1L : 0L, ENODEV);

	close(fds[0]);
	close(fds[1]);
}

/* A directory cannot be mapped. */
static void
case_mmap_directory(void)
{
	int descriptor;
	void *result;

	descriptor = open("/", O_RDONLY);
	if (descriptor < 0) {
		report("mmap-directory", 0, "open failed");
		return;
	}

	result = mmap(NULL, probe_page, PROT_READ, MAP_PRIVATE, descriptor, 0);
	report_errno("mmap-directory", (result == MAP_FAILED) ? -1L : 0L, ENODEV);

	close(descriptor);
}

/* A socket cannot be mapped. */
static void
case_mmap_socket(void)
{
	int fds[2];
	void *result;

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
		report("mmap-socket", 0, "socketpair failed");
		return;
	}

	result = mmap(NULL, probe_page, PROT_READ, MAP_PRIVATE, fds[0], 0);
	report_errno("mmap-socket", (result == MAP_FAILED) ? -1L : 0L, ENODEV);

	close(fds[0]);
	close(fds[1]);
}

/* A device that offers no mapping is ENODEV, shared or private. */
static void
case_mmap_device(void)
{
	int descriptor;
	void *result;

	descriptor = open("/dev/null", O_RDWR);
	if (descriptor < 0) {
		report("mmap-device", 0, "open failed");
		return;
	}

	result = mmap(NULL, probe_page, PROT_READ, MAP_SHARED, descriptor, 0);
	report_errno("mmap-device-shared", (result == MAP_FAILED) ? -1L : 0L, ENODEV);

	result = mmap(NULL, probe_page, PROT_READ, MAP_PRIVATE, descriptor, 0);
	report_errno("mmap-device-private", (result == MAP_FAILED) ? -1L : 0L, ENODEV);

	close(descriptor);
}

/* A regular file not open for reading is EACCES. */
static void
case_mmap_unreadable(void)
{
	char path[128];
	int descriptor;
	void *result;

	descriptor = open_regular_file(path, sizeof(path), "wo", O_WRONLY);
	if (descriptor < 0) {
		report("mmap-unreadable", 0, "open failed");
		return;
	}

	result = mmap(NULL, probe_page, PROT_READ, MAP_PRIVATE, descriptor, 0);
	report_errno("mmap-unreadable", (result == MAP_FAILED) ? -1L : 0L, EACCES);

	close(descriptor);
	unlink(path);
}

/* A negative descriptor is EBADF, not a lookup of some path. */
static void
case_fd_negative(void)
{
	long result;

	result = fchmod(-1, 0600);
	report_errno("fchmod-negative", result, EBADF);

	result = fchown(-1, (uid_t)-1, (gid_t)-1);
	report_errno("fchown-negative", result, EBADF);

	result = futimens(-1, NULL);
	report_errno("futimens-negative", result, EBADF);
}

/* A closed descriptor is EBADF as well. */
static void
case_fd_closed(void)
{
	char path[128];
	int descriptor;
	long result;

	descriptor = open_regular_file(path, sizeof(path), "closed", O_RDWR);
	if (descriptor < 0) {
		report("fd-closed", 0, "open failed");
		return;
	}
	close(descriptor);
	unlink(path);

	result = fchmod(descriptor, 0600);
	report_errno("fchmod-closed", result, EBADF);

	result = fchown(descriptor, (uid_t)-1, (gid_t)-1);
	report_errno("fchown-closed", result, EBADF);

	result = futimens(descriptor, NULL);
	report_errno("futimens-closed", result, EBADF);
}

/* Runs one setreuid case in a forked child, so that the credentials of this process stay. */
static void
case_ids_user(
	const char *name,
	uid_t real,
	uid_t effective,
	uid_t want_real,
	uid_t want_effective,
	uid_t want_saved)
{
	pid_t child;
	int status;

	fflush(stdout);
	child = fork();
	if (child < 0) {
		report(name, 0, "fork failed");
		return;
	}
	if (child == 0)
		_exit(child_user(real, effective, want_real, want_effective, want_saved));

	/* The child's own line says what it saw; its status says whether it passed. */
	status = wait_child(child);
	report(name, status == 0, "see the line above");
}

/* Runs one setregid case in a forked child. */
static void
case_ids_group(
	const char *name,
	gid_t real,
	gid_t effective,
	gid_t want_real,
	gid_t want_effective,
	gid_t want_saved)
{
	pid_t child;
	int status;

	fflush(stdout);
	child = fork();
	if (child < 0) {
		report(name, 0, "fork failed");
		return;
	}
	if (child == 0)
		_exit(child_group(real, effective, want_real, want_effective, want_saved));

	status = wait_child(child);
	report(name, status == 0, "see the line above");
}

/* Runs one case of a caller without privilege in a forked child. */
static void
case_unprivileged(
	const char *name,
	int group,
	unsigned long target,
	int want_errno,
	unsigned long want_real,
	unsigned long want_effective,
	unsigned long want_saved)
{
	pid_t child;
	int status;

	fflush(stdout);
	child = fork();
	if (child < 0) {
		report(name, 0, "fork failed");
		return;
	}
	if (child == 0)
		_exit(child_unprivileged(group, target, want_errno, want_real, want_effective, want_saved));

	status = wait_child(child);
	report(name, status == 0, "see the line above");
}

/*
 * Drops to real and effective identity 1000 with saved identity 0, asks for
 * the effective identity target with setreuid or setregid, and compares the
 * outcome and the three identities with what the standard says.
 */
static int
child_unprivileged(
	int group,
	unsigned long target,
	int want_errno,
	unsigned long want_real,
	unsigned long want_effective,
	unsigned long want_saved)
{
	unsigned long got_real;
	unsigned long got_effective;
	unsigned long got_saved;
	uid_t user_ids[3];
	gid_t group_ids[3];
	int result;
	int saved_errno;

	/* The group identities are set first, while the process may still set them. */
	if (setresgid(PROBE_OTHER, PROBE_OTHER, 0) != 0 ||
	    setresuid(PROBE_OTHER, PROBE_OTHER, 0) != 0) {
		printf("POSIXERRNO child: dropping the identities failed, errno %d\n", errno);
		fflush(stdout);
		return 1;
	}

	/* The effective user is no longer 0, so the call must be refused or allowed by the saved identity alone. */
	if (group)
		result = setregid((gid_t)-1, (gid_t)target);
	else
		result = setreuid((uid_t)-1, (uid_t)target);
	saved_errno = errno;

	/* Reads the identities the call left. */
	if (group) {
		getresgid(&group_ids[0], &group_ids[1], &group_ids[2]);
		got_real = group_ids[0];
		got_effective = group_ids[1];
		got_saved = group_ids[2];
	} else {
		getresuid(&user_ids[0], &user_ids[1], &user_ids[2]);
		got_real = user_ids[0];
		got_effective = user_ids[1];
		got_saved = user_ids[2];
	}

	/* A call that was to be refused fails with the error; one that was not succeeds. */
	if (want_errno != 0 && !(result == -1 && saved_errno == want_errno)) {
		printf("POSIXERRNO child: returned %d errno %d, wanted errno %d\n", result, saved_errno, want_errno);
		fflush(stdout);
		return 1;
	}
	if (want_errno == 0 && result != 0) {
		printf("POSIXERRNO child: failed with errno %d, wanted success\n", saved_errno);
		fflush(stdout);
		return 1;
	}

	/* Compares what the call left with what the standard says. */
	if (got_real != want_real || got_effective != want_effective || got_saved != want_saved) {
		printf("POSIXERRNO child: ids real %lu effective %lu saved %lu, wanted %lu %lu %lu\n",
		    got_real, got_effective, got_saved, want_real, want_effective, want_saved);
		fflush(stdout);
		return 1;
	}
	return 0;
}

/* Sets the saved user identity apart from the others, calls setreuid and compares the three identities. */
static int
child_user(
	uid_t real,
	uid_t effective,
	uid_t want_real,
	uid_t want_effective,
	uid_t want_saved)
{
	uid_t got_real;
	uid_t got_effective;
	uid_t got_saved;

	/* Starts from real 0, effective 0 and a saved identity that the call could tell apart. */
	if (setresuid(0, 0, PROBE_SAVED) != 0) {
		printf("POSIXERRNO child: setresuid failed, errno %d\n", errno);
		fflush(stdout);
		return 1;
	}
	if (setreuid(real, effective) != 0) {
		printf("POSIXERRNO child: setreuid failed, errno %d\n", errno);
		fflush(stdout);
		return 1;
	}
	if (getresuid(&got_real, &got_effective, &got_saved) != 0) {
		printf("POSIXERRNO child: getresuid failed, errno %d\n", errno);
		fflush(stdout);
		return 1;
	}

	/* Compares what the call left with what the standard says. */
	if (got_real != want_real || got_effective != want_effective || got_saved != want_saved) {
		printf("POSIXERRNO child: uids real %ld effective %ld saved %ld, wanted %ld %ld %ld\n",
		    (long)got_real, (long)got_effective, (long)got_saved,
		    (long)want_real, (long)want_effective, (long)want_saved);
		fflush(stdout);
		return 1;
	}
	return 0;
}

/* Sets the saved group identity apart from the others, calls setregid and compares the three identities. */
static int
child_group(
	gid_t real,
	gid_t effective,
	gid_t want_real,
	gid_t want_effective,
	gid_t want_saved)
{
	gid_t got_real;
	gid_t got_effective;
	gid_t got_saved;

	if (setresgid(0, 0, PROBE_SAVED) != 0) {
		printf("POSIXERRNO child: setresgid failed, errno %d\n", errno);
		fflush(stdout);
		return 1;
	}
	if (setregid(real, effective) != 0) {
		printf("POSIXERRNO child: setregid failed, errno %d\n", errno);
		fflush(stdout);
		return 1;
	}
	if (getresgid(&got_real, &got_effective, &got_saved) != 0) {
		printf("POSIXERRNO child: getresgid failed, errno %d\n", errno);
		fflush(stdout);
		return 1;
	}

	if (got_real != want_real || got_effective != want_effective || got_saved != want_saved) {
		printf("POSIXERRNO child: gids real %ld effective %ld saved %ld, wanted %ld %ld %ld\n",
		    (long)got_real, (long)got_effective, (long)got_saved,
		    (long)want_real, (long)want_effective, (long)want_saved);
		fflush(stdout);
		return 1;
	}
	return 0;
}

/* Waits for a child and returns 0 when it exited with status 0. */
static int
wait_child(
	pid_t child)
{
	int status;

	if (waitpid(child, &status, 0) < 0)
		return 1;
	if (!WIFEXITED(status))
		return 1;
	return WEXITSTATUS(status);
}
