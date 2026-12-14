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

static long path_limit(int name);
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
		/* Returns the computed result. */
		return 64;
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
		return PATH_MAX;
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
		/* Returns the computed result. */
		return 32;
	case _SC_THREAD_DESTRUCTOR_ITERATIONS:
		/* Returns the computed result. */
		return 4;
	case _SC_THREAD_STACK_MIN:
		/* Returns the computed result. */
		return 65536;
	case _SC_THREAD_THREADS_MAX:
		/* Returns the computed result. */
		return 64;
	case _SC_SEM_NSEMS_MAX:
		/* Returns the computed result. */
		return 64;
	case _SC_SEM_VALUE_MAX:
		/* Returns the computed result. */
		return 0x7fffffffL;
	case _SC_MQ_OPEN_MAX:
		/* Returns the computed result. */
		return 16;
	case _SC_MQ_PRIO_MAX:
		/* Returns the computed result. */
		return 32;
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
	default:
		break;
	}
	errno = EINVAL;

	/* Reports operation failure. */
	return -1;
}

/*
 * Implements the pathconf operation.
 */
long
pathconf(
	const char *path,
	int name)
{
	long function_result;
	struct stat status;

	/* Handles the path availability. */
	if (path == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed stat operation. */
	if (stat(path, &status) != 0)
		return -1;

	/* Obtains the path limit result. */
	function_result = path_limit(name);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the fpathconf operation.
 */
long
fpathconf(
	int descriptor,
	int name)
{
	long function_result;
	struct stat status;

	/* Handles a failed fstat operation. */
	if (fstat(descriptor, &status) != 0)
		return -1;

	/* Obtains the path limit result. */
	function_result = path_limit(name);

	/* Returns the computed result. */
	return function_result;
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

/* Supports the path limit operation. */
static long
path_limit(
	int name)
{
	/* Dispatch the selected operation case. */
	switch (name) {
	case _PC_LINK_MAX:
		/* Returns the computed result. */
		return 32767;
	case _PC_MAX_CANON:
		/* The longest canonical line a terminal takes, as <limits.h> says. */
		return MAX_CANON;
	case _PC_MAX_INPUT:
		/* The bytes a terminal's input queue holds, as <limits.h> says. */
		return MAX_INPUT;
	case _PC_NAME_MAX:
		/* Returns the computed result. */
		return NAME_MAX;
	case _PC_PATH_MAX:
		/* Returns the computed result. */
		return PATH_MAX;
	case _PC_PIPE_BUF:
		/* Returns the computed result. */
		return 512;
	case _PC_CHOWN_RESTRICTED:
		/* Reports operation failure. */
		return 1;
	case _PC_NO_TRUNC:
		/* Reports operation failure. */
		return 1;
	case _PC_VDISABLE:
		/* Returns the computed result. */
		return 0xff;
	case _PC_TEXTDOMAIN_MAX:
		/* Returns the computed result. */
		return TEXTDOMAIN_MAX;
	default:
		errno = EINVAL;

		/* Reports operation failure. */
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
		/* No flags and nothing in the environment: the defaults are the environment, threads included. */
		return "";
	default:
		break;
	}

	/* No string for that name. */
	return NULL;
}
