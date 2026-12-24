/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * keiland-pdf's confinement on Linux: the process is told to end when the
 * thread that started it does (PR_SET_PDEATHSIG; if that thread's process
 * had ended before, the parent's number no longer matches and the helper
 * ends now), no core is made and no other process may look into it, every
 * descriptor past the shared file's is closed, the limits of memory,
 * processor time and file size must be set (the program that starts the
 * helper sets them), no new privileges, then a seccomp filter that lets it
 * read and write the descriptors it has, map memory that cannot run (the
 * shared file too: the other side copies the pixels out), read the clock
 * and random bytes and end; opening a file (openat, which the C library
 * uses) is refused with EACCES (the shared libpdf looks for a substitute
 * font file, which it then goes without) and any other system call ends the
 * process (SECCOMP_RET_KILL_PROCESS).  It is entered before a byte of a
 * request is read.
 */

#include "userland/desktop/pdfhelper/serve.h"
#include "userland/desktop/pdfhelper/protocol.h"

#include <errno.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

/* The machine the filter is for (another one's calls are refused). */
#if defined(__x86_64__)
#define CONFINE_ARCH		AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define CONFINE_ARCH		AUDIT_ARCH_AARCH64
#endif

/* Where the filter reads the call's number, its machine and its third argument (the protection of mmap and mprotect). */
#define CONFINE_NR		(offsetof(struct seccomp_data, nr))
#define CONFINE_ARCH_AT		(offsetof(struct seccomp_data, arch))
#define CONFINE_ARG2		(offsetof(struct seccomp_data, args[2]))

/* A call let through as it is: its number compared, allowed when it matches. */
#define CONFINE_ALLOW(name) \
	BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (name), 0, 1), \
	BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)

/* A call let through when its protection cannot run code. */
#define CONFINE_ALLOW_NO_EXEC(name) \
	BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (name), 0, 3), \
	BPF_STMT(BPF_LD | BPF_W | BPF_ABS, CONFINE_ARG2), \
	BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, PROT_EXEC, 1, 0), \
	BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)

/* Forward declarations. */
static int confine_parent(const char *parent);
static int confine_limited(int resource);
static int confine_filter(void);

/*
 * Enters the confinement.  Returns 0, or an errno value when it cannot be
 * had (the program then ends).
 */
int
pdfh_confine(
	const char *parent)
{
	struct rlimit none;
	long closed;
	int error;
	int status;

	/* The end with the parent, set before anything else can fail. */
	error = confine_parent(parent);
	if (error != 0)
		return error;

	/* No core, and no other process reads this one's memory, where the document is. */
	none.rlim_cur = 0;
	none.rlim_max = 0;
	status = setrlimit(RLIMIT_CORE, &none);
	if (status != 0)
		return errno;
	status = prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
	if (status != 0)
		return errno;

	/* Only the descriptors of the protocol stay: the filter lets every open one be read. */
	closed = syscall(__NR_close_range, (unsigned)(PDFP_FD_SLOTS + 1), ~0U, 0U);
	if (closed != 0)
		return errno;

	/* The limits the process that started the helper must have set. */
	error = confine_limited(RLIMIT_AS);
	if (error != 0)
		return error;
	error = confine_limited(RLIMIT_CPU);
	if (error != 0)
		return error;
	error = confine_limited(RLIMIT_FSIZE);
	if (error != 0)
		return error;

	/* The filter. */
	error = confine_filter();
	if (error != 0)
		return error;

	/* Succeeded: the process computes and talks on its descriptors only. */
	return 0;
}

/* Asks to be ended with the parent, and checks the parent is the one named. */
static int
confine_parent(
	const char *parent)
{
	char *end;
	long number;
	pid_t now;
	int status;

	/* The number of the process that started the helper. */
	if (parent == NULL)
		return EINVAL;
	errno = 0;
	number = strtol(parent, &end, 10);
	if (errno != 0 || end == parent || *end != '\0' || number <= 0)
		return EINVAL;

	/* The end of the thread that started it ends this process. */
	status = prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0);
	if (status != 0)
		return errno;

	/* A parent that ended before the setting left this process to another, which need not be process 1. */
	now = getppid();
	if (now != (pid_t)number)
		return ESRCH;

	/* Succeeded: the helper ends with its parent. */
	return 0;
}

/* Checks that a resource has a limit; 0, or an errno value. */
static int
confine_limited(
	int resource)
{
	struct rlimit limit;
	int status;

	/* The limit in force. */
	status = getrlimit(resource, &limit);
	if (status != 0)
		return errno;
	if (limit.rlim_cur == RLIM_INFINITY)
		return EPERM;

	/* Succeeded: the resource is bounded. */
	return 0;
}

/* Sets no new privileges and the system call filter; 0 or an errno value. */
static int
confine_filter(void)
{
	struct sock_filter filter[] = {
		/* The machine's calls only. */
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, CONFINE_ARCH_AT),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, CONFINE_ARCH, 1, 0),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

		/* mmap and mprotect without PROT_EXEC (the number reloaded after each look at the protection). */
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, CONFINE_NR),
		CONFINE_ALLOW_NO_EXEC(__NR_mmap),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, CONFINE_NR),
		CONFINE_ALLOW_NO_EXEC(__NR_mprotect),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, CONFINE_NR),

		/* The descriptors it has, memory, the clock, random bytes, the end. */
		CONFINE_ALLOW(__NR_read),
		CONFINE_ALLOW(__NR_write),
		CONFINE_ALLOW(__NR_pread64),
		CONFINE_ALLOW(__NR_pwrite64),
		CONFINE_ALLOW(__NR_lseek),
		CONFINE_ALLOW(__NR_fstat),
		CONFINE_ALLOW(__NR_close),
		CONFINE_ALLOW(__NR_munmap),
		CONFINE_ALLOW(__NR_mremap),
		CONFINE_ALLOW(__NR_madvise),
		CONFINE_ALLOW(__NR_brk),
		CONFINE_ALLOW(__NR_futex),
		CONFINE_ALLOW(__NR_clock_gettime),
		CONFINE_ALLOW(__NR_getrandom),
		CONFINE_ALLOW(__NR_rt_sigreturn),
		CONFINE_ALLOW(__NR_exit),
		CONFINE_ALLOW(__NR_exit_group),

		/* Opening a file is refused, not fatal. */
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_openat, 0, 1),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES),

		/* Anything else ends the process. */
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS)
	};
	struct sock_fprog program;
	int status;

	/* No new privileges, which a filter set without CAP_SYS_ADMIN needs. */
	status = prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
	if (status != 0)
		return errno;

	/* The filter. */
	program.len = (unsigned short)(sizeof(filter) / sizeof(filter[0]));
	program.filter = filter;
	status = prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program, 0, 0);
	if (status != 0)
		return errno;

	/* Succeeded: the filter is in force. */
	return 0;
}
