/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sysconf(), pathconf(), fpathconf() and confstr(): the system's
 * configurable limits, options and strings.
 */

#include "account-internal.h"
#include "sysconf-internal.h"

#include <uapi/process.h>
#include <sys/sysctl.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/uio.h>
#include <unistd.h>

/*
 * The kernel's timer pool is shared by the whole system, so all a process is
 * promised is the POSIX minimum, _POSIX_TIMER_MAX.
 */
#define SYSCONF_TIMER_MAX ((long)_POSIX_TIMER_MAX)

/*
 * The longest target of a symbolic link: the system call takes the target in
 * a buffer of PATH_MAX bytes, terminator included, so PATH_MAX - 1.  ufs
 * keeps a target longer than its inode holds in one block of the volume
 * (it refuses to mount a volume whose block is smaller than 4096 bytes),
 * tmpfs stores the target as it is, and an overlay
 * writes to its upper file system.
 */
#define SYSCONF_SYMLINK_MAX ((long)PATH_MAX - 1L)

/*
 * The finest the timestamps of a FAT volume are: its access time is a date,
 * so one day in nanoseconds.  ufs and tmpfs keep nanoseconds.
 */
#define SYSCONF_FAT_TIMESTAMP_RESOLUTION 86400000000000LL

/*
 * The longest path, terminator included, that the FAT and overlay file
 * systems take inside one volume: their drivers keep a path relative to the
 * volume in 255 bytes and a terminator.
 */
#define SYSCONF_SMALL_FS_PATH_MAX 256L

/* sysconf() reports NSIG as the number of signals <limits.h> bounds. */
_Static_assert(NSIG == NSIG_MAX, "NSIG_MAX of <limits.h> is NSIG");

/*
 * sysconf() reports ARG_MAX of <limits.h> as the exec argument limit, so it
 * must stay the byte budget the kernel enforces.  <limits.h> does not include
 * the kernel header, so the value is written in both places and checked here.
 */
_Static_assert(ARG_MAX == KERN_ARG_MAX, "ARG_MAX of <limits.h> is KERN_ARG_MAX");

static long physical_pages(void);
static long path_limit(int name, const struct stat *status, const struct statvfs *file_system, int have_file_system);
static int path_on_fat(const struct statvfs *file_system, int have_file_system);
static int path_on_overlay(const struct statvfs *file_system, int have_file_system);
static const char *confstr_value(int name);

/*
 * Implements the sysconf operation.
 */
long
sysconf(
	int name)
{
	long function_result;
	struct rlimit limit;
	uint32_t cpus;
	size_t cpus_size;

	/* Dispatch the selected operation case. */
	switch (name) {
	case _SC_PAGE_SIZE:
		/* Returns the computed result. */
		return KERN_USER_PAGE_SIZE;
	case _SC_OPEN_MAX:

	/* Computes the function result. */
	function_result = getrlimit(RLIMIT_NOFILE, &limit) == 0
		   ? (long)limit.rlim_cur
		   : -1;

	/* Returns the computed result. */
	return function_result;
	case _SC_CLK_TCK:
		/* Returns the fixed unit of the times(2) record. */
		return (long)KERN_PROCESS_TIMES_HZ;
	case _SC_JOB_CONTROL:
		/* Returns the computed result. */
		return _POSIX_JOB_CONTROL;
	case _SC_THREADS:
		/* Returns the computed result. */
		return _POSIX_THREADS;
	case _SC_THREAD_PROCESS_SHARED:
		/* Returns the computed result. */
		return _POSIX_THREAD_PROCESS_SHARED;
	case _SC_REALTIME_SIGNALS:
		/* Returns the computed result. */
		return _POSIX_REALTIME_SIGNALS;
	case _SC_SHARED_MEMORY_OBJECTS:
		/* Returns the computed result. */
		return _POSIX_SHARED_MEMORY_OBJECTS;
	case _SC_SEMAPHORES:
		/* Returns the computed result. */
		return _POSIX_SEMAPHORES;
	case _SC_MESSAGE_PASSING:
		/* Returns the computed result. */
		return _POSIX_MESSAGE_PASSING;
	case _SC_DEVICE_CONTROL:
		/* Returns the computed result. */
		return _POSIX_DEVICE_CONTROL;
	case _SC_VERSION:
		/* Returns the computed result. */
		return _POSIX_VERSION;
	case _SC_2_VERSION:
		/* Returns the computed result. */
		return _POSIX2_VERSION;
	case _SC_ARG_MAX:
		/* Returns the computed result. */
		return ARG_MAX;
	case _SC_CHILD_MAX:
		/*
		 * The kernel puts no limit on the processes (fork fails only
		 * when memory runs out), so there is none to report: -1 with
		 * errno untouched.
		 */
		return -1;
	case _SC_GETPW_R_SIZE_MAX:
		/*
		 * One password entry is a few short strings and the buffer
		 * holds all of them at once.  This is what a caller who will
		 * not guess is given, so it is generous rather than tight.
		 */
		return 1024;
	case _SC_GETGR_R_SIZE_MAX:
		/*
		 * getgrnam() decodes a group, member list included, into a
		 * buffer of this size, so any group it can return fits one.
		 */
		return ACCOUNT_RESULT_MAX;
	case _SC_TTY_NAME_MAX:
		/*
		 * ttyname() keeps a path-sized buffer, so a terminal name it
		 * finds anywhere under /dev fits one of this size.
		 */
		return TTY_NAME_MAX;
	case _SC_IOV_MAX:
		/*
		 * The kernel's readv and writev take at most this many
		 * buffers (Python's asyncio asks for it on import, T1-508).
		 */
		return IOV_MAX;
	case _SC_STREAM_MAX:
		/* Returns the computed result. */
		return 32;
	case _SC_THREAD_KEYS_MAX:
		/* The keys the thread-specific data of one process holds. */
		return PTHREAD_KEYS_MAX;
	case _SC_THREAD_DESTRUCTOR_ITERATIONS:
		/* The rounds of destructors a thread's exit runs. */
		return PTHREAD_DESTRUCTOR_ITERATIONS;
	case _SC_THREAD_STACK_MIN:
		/* The least stack size a thread is created with. */
		return (long)PTHREAD_STACK_MIN;
	case _SC_THREAD_THREADS_MAX:
		/*
		 * The kernel puts no limit on the threads of a process, so
		 * there is none to report: -1 with errno untouched.
		 */
		return -1;
	case _SC_SEM_NSEMS_MAX:
		/*
		 * The named semaphores are not counted against a limit, so
		 * there is none to report: -1 with errno untouched.
		 */
		return -1;
	case _SC_SEM_VALUE_MAX:
		/* The largest value a semaphore holds. */
		return (long)SEM_VALUE_MAX;
	case _SC_MQ_OPEN_MAX:
		/*
		 * A message queue is a descriptor, so only the limit on open
		 * descriptors bounds how many a process holds: there is no
		 * determinate limit, reported as -1 with errno untouched.
		 */
		return -1;
	case _SC_MQ_PRIO_MAX:
		/* The highest priority a message queue takes. */
		return MQ_PRIO_MAX;
	case _SC_TIMERS:
		/* Returns the computed result. */
		return _POSIX_TIMERS;
	case _SC_XOPEN_VERSION:
		/* Returns the computed result. */
		return _XOPEN_VERSION;
	case _SC_XOPEN_UNIX:
		/* Returns the computed result. */
		return _XOPEN_UNIX;
	case _SC_RTSIG_MAX:
		/* Returns the computed result. */
		return SIGRTMAX - SIGRTMIN + 1;
	case _SC_SIGQUEUE_MAX:
		/* Returns the computed result. */
		return SIGQUEUE_MAX;
	case _SC_NPROCESSORS_CONF:
	case _SC_NPROCESSORS_ONLN:
		cpus_size = sizeof(cpus);

		/* Handles a failed sysctlbyname operation. */
		if (sysctlbyname(name == _SC_NPROCESSORS_CONF ? "hw.ncpu"
							      : "hw.ncpuonline",
				 &cpus, &cpus_size, NULL, 0) == 0 &&
		    cpus_size == sizeof(cpus))

			/* Returns the computed result. */
			return (long)cpus;

		/* Reports operation failure. */
		return -1;
	case _SC_PHYS_PAGES:
		/* The machine's memory, in pages of _SC_PAGESIZE bytes. */
		return physical_pages();
	/*
	 * The options and option groups: the value <unistd.h> gives the
	 * option's macro, which is 1 or a version for an option the system
	 * provides and -1 for one it does not.  The -1 is the standard's
	 * answer for an option that is not there, so errno stays as it was.
	 */
	case _SC_2_CHAR_TERM:
		return (long)_POSIX2_CHAR_TERM;
	case _SC_2_C_BIND:
		return (long)_POSIX2_C_BIND;
	case _SC_2_C_DEV:
		return (long)_POSIX2_C_DEV;
	case _SC_2_FORT_RUN:
		return (long)_POSIX2_FORT_RUN;
	case _SC_2_LOCALEDEF:
		return (long)_POSIX2_LOCALEDEF;
	case _SC_2_SW_DEV:
		return (long)_POSIX2_SW_DEV;
	case _SC_2_UPE:
		return (long)_POSIX2_UPE;
	case _SC_ADVISORY_INFO:
		return (long)_POSIX_ADVISORY_INFO;
	case _SC_ASYNCHRONOUS_IO:
		return (long)_POSIX_ASYNCHRONOUS_IO;
	case _SC_BARRIERS:
		return (long)_POSIX_BARRIERS;
	case _SC_CLOCK_SELECTION:
		return (long)_POSIX_CLOCK_SELECTION;
	case _SC_CPUTIME:
		return (long)_POSIX_CPUTIME;
	case _SC_FSYNC:
		return (long)_POSIX_FSYNC;
	case _SC_IPV6:
		return (long)_POSIX_IPV6;
	case _SC_MAPPED_FILES:
		return (long)_POSIX_MAPPED_FILES;
	case _SC_MEMLOCK:
		return (long)_POSIX_MEMLOCK;
	case _SC_MEMLOCK_RANGE:
		return (long)_POSIX_MEMLOCK_RANGE;
	case _SC_MEMORY_PROTECTION:
		return (long)_POSIX_MEMORY_PROTECTION;
	case _SC_MONOTONIC_CLOCK:
		return (long)_POSIX_MONOTONIC_CLOCK;
	case _SC_PRIORITIZED_IO:
		return (long)_POSIX_PRIORITIZED_IO;
	case _SC_PRIORITY_SCHEDULING:
		return (long)_POSIX_PRIORITY_SCHEDULING;
	case _SC_RAW_SOCKETS:
		return (long)_POSIX_RAW_SOCKETS;
	case _SC_READER_WRITER_LOCKS:
		return (long)_POSIX_READER_WRITER_LOCKS;
	case _SC_REGEXP:
		return (long)_POSIX_REGEXP;
	case _SC_SAVED_IDS:
		return (long)_POSIX_SAVED_IDS;
	case _SC_SHELL:
		return (long)_POSIX_SHELL;
	case _SC_SPAWN:
		return (long)_POSIX_SPAWN;
	case _SC_SPIN_LOCKS:
		return (long)_POSIX_SPIN_LOCKS;
	case _SC_SPORADIC_SERVER:
		return (long)_POSIX_SPORADIC_SERVER;
	case _SC_SYNCHRONIZED_IO:
		return (long)_POSIX_SYNCHRONIZED_IO;
	case _SC_THREAD_ATTR_STACKADDR:
		return (long)_POSIX_THREAD_ATTR_STACKADDR;
	case _SC_THREAD_ATTR_STACKSIZE:
		return (long)_POSIX_THREAD_ATTR_STACKSIZE;
	case _SC_THREAD_CPUTIME:
		return (long)_POSIX_THREAD_CPUTIME;
	case _SC_THREAD_PRIORITY_SCHEDULING:
		return (long)_POSIX_THREAD_PRIORITY_SCHEDULING;
	case _SC_THREAD_PRIO_INHERIT:
		return (long)_POSIX_THREAD_PRIO_INHERIT;
	case _SC_THREAD_PRIO_PROTECT:
		return (long)_POSIX_THREAD_PRIO_PROTECT;
	case _SC_THREAD_ROBUST_PRIO_INHERIT:
		return (long)_POSIX_THREAD_ROBUST_PRIO_INHERIT;
	case _SC_THREAD_ROBUST_PRIO_PROTECT:
		return (long)_POSIX_THREAD_ROBUST_PRIO_PROTECT;
	case _SC_THREAD_SAFE_FUNCTIONS:
		return (long)_POSIX_THREAD_SAFE_FUNCTIONS;
	case _SC_THREAD_SPORADIC_SERVER:
		return (long)_POSIX_THREAD_SPORADIC_SERVER;
	case _SC_TIMEOUTS:
		return (long)_POSIX_TIMEOUTS;
	case _SC_TYPED_MEMORY_OBJECTS:
		return (long)_POSIX_TYPED_MEMORY_OBJECTS;
	case _SC_V7_ILP32_OFF32:
		return (long)_POSIX_V7_ILP32_OFF32;
	case _SC_V7_ILP32_OFFBIG:
		return (long)_POSIX_V7_ILP32_OFFBIG;
	case _SC_V7_LP64_OFF64:
		return (long)_POSIX_V7_LP64_OFF64;
	case _SC_V7_LPBIG_OFFBIG:
		return (long)_POSIX_V7_LPBIG_OFFBIG;
	case _SC_V8_ILP32_OFF32:
		return (long)_POSIX_V8_ILP32_OFF32;
	case _SC_V8_ILP32_OFFBIG:
		return (long)_POSIX_V8_ILP32_OFFBIG;
	case _SC_V8_LP64_OFF64:
		return (long)_POSIX_V8_LP64_OFF64;
	case _SC_V8_LPBIG_OFFBIG:
		return (long)_POSIX_V8_LPBIG_OFFBIG;
	case _SC_XOPEN_CRYPT:
		return (long)_XOPEN_CRYPT;
	case _SC_XOPEN_ENH_I18N:
		return (long)_XOPEN_ENH_I18N;
	case _SC_XOPEN_REALTIME:
		return (long)_XOPEN_REALTIME;
	case _SC_XOPEN_REALTIME_THREADS:
		return (long)_XOPEN_REALTIME_THREADS;
	case _SC_XOPEN_SHM:
		return (long)_XOPEN_SHM;
	case _SC_XOPEN_UUCP:
		return (long)_XOPEN_UUCP;

	/*
	 * The limits that have no bound on this system: -1 with errno
	 * untouched.  lio_listio() and atexit() take as many entries as
	 * memory allows, aio has no queue limit, and there is no sporadic
	 * server to bound.
	 */
	case _SC_AIO_LISTIO_MAX:
		return -1;
	case _SC_AIO_MAX:
		return -1;
	case _SC_ATEXIT_MAX:
		return -1;
	case _SC_SS_REPL_MAX:
		return -1;

	/*
	 * The limits <limits.h> fixes: the value of the macro of the same
	 * name.
	 */
	case _SC_AIO_PRIO_DELTA_MAX:
		return (long)AIO_PRIO_DELTA_MAX;
	case _SC_DELAYTIMER_MAX:
		return (long)DELAYTIMER_MAX;
	case _SC_LOGIN_NAME_MAX:
		return (long)LOGIN_NAME_MAX;
	case _SC_NGROUPS_MAX:
		return (long)NGROUPS_MAX;
	case _SC_SYMLOOP_MAX:
		return (long)SYMLOOP_MAX;
	case _SC_TZNAME_MAX:
		return (long)TZNAME_MAX;
	case _SC_HOST_NAME_MAX:
		return (long)HOST_NAME_MAX;
	case _SC_LINE_MAX:
		return (long)LINE_MAX;
	case _SC_RE_DUP_MAX:
		return (long)RE_DUP_MAX;
	case _SC_COLL_WEIGHTS_MAX:
		return (long)COLL_WEIGHTS_MAX;
	case _SC_EXPR_NEST_MAX:
		return (long)EXPR_NEST_MAX;
	case _SC_BC_BASE_MAX:
		return (long)BC_BASE_MAX;
	case _SC_BC_DIM_MAX:
		return (long)BC_DIM_MAX;
	case _SC_BC_SCALE_MAX:
		return (long)BC_SCALE_MAX;
	case _SC_BC_STRING_MAX:
		return (long)BC_STRING_MAX;
	case _SC_NSIG:
		/* One more than the highest signal number. */
		return (long)NSIG;
	case _SC_TIMER_MAX:
		/* The kernel's timer pool is shared, so only the POSIX minimum is promised. */
		return SYSCONF_TIMER_MAX;
	default:
		break;
	}
	errno = EINVAL;

	/* Reports operation failure. */
	return -1;
}

/*
 * Reports a configurable limit or option of the file a path names.
 *
 * Some answers depend on the file system the file is on (statvfs() names
 * it); when the file system cannot be found, the answers that do not depend
 * on it are still given.  A successful call leaves errno as it was.
 */
long
pathconf(
	const char *path,
	int name)
{
	struct stat status;
	struct statvfs file_system;
	long limit;
	int have_file_system;
	int saved_errno;
	int error;

	/* Refuses a missing path. */
	if (path == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* Finds the file, which has to exist. */
	error = stat(path, &status);
	if (error != 0)
		return -1;

	/* Finds the file system the file is on, which a file system with no such answer leaves out. */
	saved_errno = errno;
	have_file_system = 0;
	error = statvfs(path, &file_system);
	if (error == 0)
		have_file_system = 1;

	/* Puts back the errno that a failed lookup of the file system changed. */
	errno = saved_errno;

	/* Looks up the limit for that file and file system. */
	limit = path_limit(name, &status, &file_system, have_file_system);

	/* Succeeded: the limit, or -1 as the name's limit calls for. */
	return limit;
}

/*
 * Reports a configurable limit or option of the file a descriptor names.
 *
 * A pipe or a socket has no file system to ask, so the answers that depend
 * on one are left out for it.  A successful call leaves errno as it was.
 */
long
fpathconf(
	int descriptor,
	int name)
{
	struct stat status;
	struct statvfs file_system;
	long limit;
	int have_file_system;
	int saved_errno;
	int error;

	/* Finds the file, which has to be open. */
	error = fstat(descriptor, &status);
	if (error != 0)
		return -1;

	/* Finds the file system the file is on, which a pipe or a socket has none of. */
	saved_errno = errno;
	have_file_system = 0;
	error = fstatvfs(descriptor, &file_system);
	if (error == 0)
		have_file_system = 1;

	/* Puts back the errno that a failed lookup of the file system changed. */
	errno = saved_errno;

	/* Looks up the limit for that file and file system. */
	limit = path_limit(name, &status, &file_system, have_file_system);

	/* Succeeded: the limit, or -1 as the name's limit calls for. */
	return limit;
}

/*
 * Gives a configuration string: the utilities' search path, or for a
 * C-language compilation environment its flags and which environments are
 * the width-restricted ones (ws001-p045).  Returns the size the whole
 * string needs, its terminating null included, or 0 with EINVAL for a name
 * there is no string for.
 */
size_t
confstr(
	int name,
	char *buffer,
	size_t size)
{
	const char *value;
	size_t needed;
	size_t copied;

	/* The string of the name. */
	value = confstr_value(name);
	if (value == NULL) {
		errno = EINVAL;
		return 0;
	}
	needed = strlen(value) + 1U;

	/* As much of it as fits, always terminated. */
	if (buffer != NULL && size != 0) {
		copied = needed;
		if (copied > size)
			copied = size;
		memcpy(buffer, value, copied);
		buffer[copied - 1U] = '\0';
	}

	/* Succeeded: the size the whole string needs. */
	return needed;
}

/* Tells whether the file system is a FAT volume, which has no links and no symbolic links. */
static int
path_on_fat(
	const struct statvfs *file_system,
	int have_file_system)
{
	int different;

	/* Cannot tell without the file system. */
	if (!have_file_system)
		return 0;

	/* Compares the file system's name with the one the FAT driver registers. */
	different = strcmp(file_system->f_basetype, "fat");
	if (different != 0)
		return 0;

	/* Succeeded: the file is on a FAT volume. */
	return 1;
}

/* Tells whether the file system is an overlay, whose paths are short like a FAT volume's. */
static int
path_on_overlay(
	const struct statvfs *file_system,
	int have_file_system)
{
	int different;

	/* Cannot tell without the file system. */
	if (!have_file_system)
		return 0;

	/* Compares the file system's name with the one the overlay driver registers. */
	different = strcmp(file_system->f_basetype, "overlay");
	if (different != 0)
		return 0;

	/* Succeeded: the file is on an overlay. */
	return 1;
}

/*
 * Counts the pages of physical memory the machine has, or answers -1 with
 * errno set.
 */
static long
physical_pages(
	void)
{
	struct memory_stats stats;
	size_t length;
	uint64_t bytes;
	int status;

	/* Asks the kernel for the memory statistics, which anyone may read. */
	length = sizeof(stats);
	memset(&stats, 0, sizeof(stats));
	status = sysctlbyname("hw.memory.stats", &stats, &length, NULL, 0);
	if (status != 0)
		return -1;

	/* Refuses an answer of another length or another version. */
	if (length != sizeof(stats) || stats.version != MEMORY_STATS_VERSION) {
		errno = ENOTSUP;
		return -1;
	}

	/*
	 * Takes what the firmware said can be used when the kernel kept its
	 * table, and what the kernel manages when there was no table.
	 */
	if (stats.boot_ranges_valid != 0U)
		bytes = stats.boot_usable_bytes;
	else
		bytes = stats.physical_managed_bytes;

	/* Succeeded: the whole pages of the memory. */
	return (long)(bytes / KERN_USER_PAGE_SIZE);
}

/*
 * Gives the limit or option of a pathconf() name for one file.
 *
 * The file's status and the file system's (when it could be read) pick the
 * answer.  A limit that does not exist is -1 with errno untouched; an
 * unknown name is -1 with EINVAL.
 */
static long
path_limit(
	int name,
	const struct stat *status,
	const struct statvfs *file_system,
	int have_file_system)
{
	long long resolution;
	long bits;
	long file_system_bits;
	int regular;
	int fat;
	int overlay;

	/* Decides whether the file is on a FAT volume, which changes several answers. */
	fat = path_on_fat(file_system, have_file_system);

	/* Decides whether it is on an overlay, whose paths are short too. */
	overlay = path_on_overlay(file_system, have_file_system);

	/* Gives the answer of the name asked. */
	switch (name) {
	case _PC_LINK_MAX:
		/* A FAT volume has no hard links: every file has its one name. */
		if (fat)
			return 1;

		/* The most names one file of the other file systems has. */
		return 32767;
	case _PC_MAX_CANON:
		/* The longest canonical line a terminal takes, as <limits.h> says. */
		return MAX_CANON;
	case _PC_MAX_INPUT:
		/* The bytes a terminal's input queue holds, as <limits.h> says. */
		return MAX_INPUT;
	case _PC_NAME_MAX:
		/* The longest file name the kernel takes. */
		return NAME_MAX;
	case _PC_PATH_MAX:
		/* The FAT and overlay file systems take less than the kernel does (XSH fpathconf, _PC_PATH_MAX). */
		if (fat || overlay)
			return SYSCONF_SMALL_FS_PATH_MAX;

		/* The longest path the kernel takes. */
		return PATH_MAX;
	case _PC_PIPE_BUF:
		/* The bytes a pipe writes whole, as <limits.h> says. */
		return PIPE_BUF;
	case _PC_CHOWN_RESTRICTED:
		/* Only the super-user may give a file away. */
		return 1;
	case _PC_NO_TRUNC:
		/* A name that is too long is refused, never cut. */
		return 1;
	case _PC_VDISABLE:
		/* The byte that turns a terminal control character off. */
		return 0xff;
	case _PC_TEXTDOMAIN_MAX:
		/* The longest message domain name, as <limits.h> says. */
		return TEXTDOMAIN_MAX;
	case _PC_2_SYMLINKS:
		/* A FAT volume cannot hold a symbolic link. */
		if (fat)
			return 0;

		/* The other file systems hold them. */
		return 1;
	case _PC_ALLOC_SIZE_MIN:
	case _PC_REC_INCR_XFER_SIZE:
	case _PC_REC_MIN_XFER_SIZE:
	case _PC_REC_XFER_ALIGN:
		/*
		 * The unit the file system allocates space in is also the
		 * smallest, the increment and the alignment of the transfers
		 * it prefers.  Without the file system there is no unit to
		 * give.
		 */
		if (!have_file_system)
			return -1;

		/* The file system's unit of allocation. */
		return (long)file_system->f_frsize;
	case _PC_REC_MAX_XFER_SIZE:
		/* No file system prefers a largest transfer. */
		return -1;
	case _PC_ASYNC_IO:
		/* Whether asynchronous input and output is done for the file. */
#if _POSIX_ASYNCHRONOUS_IO > 0
		return 1;
#else
		return -1;
#endif
	case _PC_PRIO_IO:
		/* Prioritized input and output is done for no file. */
		return -1;
	case _PC_SYNC_IO:
		/* Whether the synchronized flags (O_SYNC, O_DSYNC) work on the file. */
#if _POSIX_SYNCHRONIZED_IO > 0
		return 1;
#else
		return -1;
#endif
	case _PC_FALLOC:
		/* posix_fallocate() works on a regular file only. */
		regular = S_ISREG(status->st_mode);
		if (regular)
			return 1;

		/* Any other kind of file takes no preallocation. */
		return -1;
	case _PC_FILESIZEBITS:
		/*
		 * The bits that hold the largest file's size as a signed
		 * number: 64 on ufs and 33 on a FAT volume (a 32-bit unsigned
		 * size), and never more than an off_t holds.
		 */
		file_system_bits = 64;
		if (fat)
			file_system_bits = 33;

		/* An off_t that is narrower than the file system's size cuts the answer. */
		bits = (long)(sizeof(off_t) * 8U);
		if (bits > file_system_bits)
			bits = file_system_bits;

		/* The bits of the largest size the file can have. */
		return bits;
	case _PC_SYMLINK_MAX:
		/* Every file system stores a target of up to PATH_MAX - 1 bytes. */
		return SYSCONF_SYMLINK_MAX;
	case _PC_TIMESTAMP_RESOLUTION:
		/*
		 * The coarsest of the file's timestamps, in nanoseconds; a
		 * resolution too large for a long is an overflow.
		 */
		resolution = 1;
		if (fat)
			resolution = SYSCONF_FAT_TIMESTAMP_RESOLUTION;

		/* Refuses a resolution a long cannot hold, as it is on a 32-bit target. */
		if (resolution > (long long)LONG_MAX) {
			errno = EOVERFLOW;
			return -1;
		}

		/* The resolution of the file's timestamps. */
		return (long)resolution;
	default:
		errno = EINVAL;

		/* Reports an unknown name. */
		return -1;
	}
}

/*
 * Gives the string of a confstr() name, or NULL for a name there is none
 * for.  The environments' flags are empty: zedBSD's compiler builds for the
 * target's one environment by default.
 */
static const char *
confstr_value(
	int name)
{
	/* Each name. */
	switch (name) {
	case _CS_PATH:
		/* Where the standard utilities are. */
		return "/bin:/usr/bin";
	case _CS_POSIX_V8_WIDTH_RESTRICTED_ENVS:
		/* The one environment each target builds for. */
#ifdef __LP64__
		return "POSIX_V8_LP64_OFF64";
#else
		return "POSIX_V8_ILP32_OFF32";
#endif
	case _CS_POSIX_V7_WIDTH_RESTRICTED_ENVS:
		/* The same environment, under the V7 name. */
#ifdef __LP64__
		return "POSIX_V7_LP64_OFF64";
#else
		return "POSIX_V7_ILP32_OFF32";
#endif
	case _CS_POSIX_V8_ILP32_OFF32_CFLAGS:
	case _CS_POSIX_V8_ILP32_OFF32_LDFLAGS:
	case _CS_POSIX_V8_ILP32_OFF32_LIBS:
	case _CS_POSIX_V8_ILP32_OFFBIG_CFLAGS:
	case _CS_POSIX_V8_ILP32_OFFBIG_LDFLAGS:
	case _CS_POSIX_V8_ILP32_OFFBIG_LIBS:
	case _CS_POSIX_V8_LP64_OFF64_CFLAGS:
	case _CS_POSIX_V8_LP64_OFF64_LDFLAGS:
	case _CS_POSIX_V8_LP64_OFF64_LIBS:
	case _CS_POSIX_V8_LPBIG_OFFBIG_CFLAGS:
	case _CS_POSIX_V8_LPBIG_OFFBIG_LDFLAGS:
	case _CS_POSIX_V8_LPBIG_OFFBIG_LIBS:
	case _CS_POSIX_V8_THREADS_CFLAGS:
	case _CS_POSIX_V8_THREADS_LDFLAGS:
	case _CS_V8_ENV:
	case _CS_POSIX_V7_ILP32_OFF32_CFLAGS:
	case _CS_POSIX_V7_ILP32_OFF32_LDFLAGS:
	case _CS_POSIX_V7_ILP32_OFF32_LIBS:
	case _CS_POSIX_V7_ILP32_OFFBIG_CFLAGS:
	case _CS_POSIX_V7_ILP32_OFFBIG_LDFLAGS:
	case _CS_POSIX_V7_ILP32_OFFBIG_LIBS:
	case _CS_POSIX_V7_LP64_OFF64_CFLAGS:
	case _CS_POSIX_V7_LP64_OFF64_LDFLAGS:
	case _CS_POSIX_V7_LP64_OFF64_LIBS:
	case _CS_POSIX_V7_LPBIG_OFFBIG_CFLAGS:
	case _CS_POSIX_V7_LPBIG_OFFBIG_LDFLAGS:
	case _CS_POSIX_V7_LPBIG_OFFBIG_LIBS:
	case _CS_POSIX_V7_THREADS_CFLAGS:
	case _CS_POSIX_V7_THREADS_LDFLAGS:
	case _CS_V7_ENV:
		/* No flags and nothing in the environment: the defaults are the environment, threads included. */
		return "";
	default:
		break;
	}

	/* No string for that name. */
	return NULL;
}
