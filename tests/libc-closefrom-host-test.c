/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests that closefrom() and posix_spawn_file_actions_addclosefrom_np()
 * close descriptors opened above a lowered soft RLIMIT_NOFILE limit up to the
 * kernel descriptor limit, and that the libc constant matches KERN_OPEN_MAX.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#define KERN_SPAWN_ACTION_MAX 16
#define KERN_SPAWN_PATH_MAX 256

struct zed_spawn_action {
	int operation;
	int descriptor;
	int new_descriptor;
	int flags;
	mode_t mode;
	char path[KERN_SPAWN_PATH_MAX];
};

typedef struct {
	unsigned count;
	struct zed_spawn_action actions[KERN_SPAWN_ACTION_MAX];
} zed_spawn_file_actions_t;

#define __spawn_action zed_spawn_action
#define posix_spawn_file_actions_t zed_spawn_file_actions_t
#define posix_spawn_file_actions_init zed_posix_spawn_file_actions_init
#define posix_spawn_file_actions_destroy zed_posix_spawn_file_actions_destroy
#define posix_spawn_file_actions_addclosefrom_np zed_posix_spawn_file_actions_addclosefrom_np
#define closefrom zed_closefrom

#include FUNCTIONS_INC

#undef closefrom
#undef posix_spawn_file_actions_addclosefrom_np
#undef posix_spawn_file_actions_destroy
#undef posix_spawn_file_actions_init
#undef posix_spawn_file_actions_t
#undef __spawn_action

static int total;
static int failed;

/* Records one check outcome. */
static void
check(
	long got,
	long expected,
	const char *what)
{
	total++;
	if (got == expected)
		return;

	failed++;
	printf("FAIL %s: expected %ld got %ld\n", what, expected, got);
}

/* Opens a descriptor at target_fd above the lowered limit via dup2. */
static int
open_high_fd(
	int target_fd)
{
	int source;
	int duped;

	source = open("/dev/null", O_RDONLY);
	if (source < 0)
		return -1;
	duped = dup2(source, target_fd);
	close(source);
	return duped;
}

int
main(void)
{
	struct rlimit saved_limit;
	struct rlimit low_limit;
	zed_spawn_file_actions_t actions;
	unsigned i;
	int rc;

#ifdef LIBC_KERN_OPEN_MAX
	check((long)LIBC_KERN_OPEN_MAX, (long)KERN_OPEN_MAX_HEADER,
	      "LIBC_KERN_OPEN_MAX matches KERN_OPEN_MAX");
#else
	check(0L, (long)KERN_OPEN_MAX_HEADER,
	      "LIBC_KERN_OPEN_MAX is defined");
#endif

	if (getrlimit(RLIMIT_NOFILE, &saved_limit) != 0) {
		printf("FAIL getrlimit\n");
		return 1;
	}
	if (saved_limit.rlim_max != RLIM_INFINITY && saved_limit.rlim_max < 950) {
		printf("FAIL RLIMIT_NOFILE hard limit too small (%lu)\n",
		       (unsigned long)saved_limit.rlim_max);
		return 1;
	}

	/* Ensure soft limit is at least 1024 while opening fd 900. */
	low_limit = saved_limit;
	if (low_limit.rlim_cur != RLIM_INFINITY && low_limit.rlim_cur < 1024) {
		low_limit.rlim_cur = 1024;
		check(setrlimit(RLIMIT_NOFILE, &low_limit), 0, "raise soft limit");
	}

	/* Case 1: open fd 900, lower soft limit to 64, call closefrom(3). */
	check(open_high_fd(900), 900, "dup2 fd 900 for closefrom");
	check(fcntl(900, F_GETFD) != -1 ? 1 : 0, 1, "fd 900 open before closefrom");

	low_limit.rlim_cur = 64;
	check(setrlimit(RLIMIT_NOFILE, &low_limit), 0, "lower soft limit to 64");

	rc = zed_closefrom(3);
	check(rc, 0, "closefrom(3)");
	errno = 0;
	check(fcntl(900, F_GETFD), -1, "fd 900 closed after closefrom(3)");
	check(errno, EBADF, "fd 900 EBADF after closefrom(3)");
	check(fcntl(0, F_GETFD) != -1 ? 1 : 0, 1, "stdin still open");

	/* Case 2: restore soft limit, open fd 900, lower soft limit to 64, run addclosefrom_np. */
	check(setrlimit(RLIMIT_NOFILE, &saved_limit), 0, "restore soft limit");
	check(open_high_fd(900), 900, "dup2 fd 900 for posix_spawn");
	check(fcntl(900, F_GETFD) != -1 ? 1 : 0, 1, "fd 900 open before spawn");

	low_limit.rlim_cur = 64;
	check(setrlimit(RLIMIT_NOFILE, &low_limit), 0, "lower soft limit to 64 again");

	check(zed_posix_spawn_file_actions_init(&actions), 0, "file_actions_init");
	check(zed_posix_spawn_file_actions_addclosefrom_np(&actions, 3), 0,
	      "addclosefrom_np(3)");
	for (i = 0; i < actions.count; i++) {
		if (actions.actions[i].operation == SPAWN_ACTION_CLOSEFROM)
			spawn_close_from(actions.actions[i].descriptor);
	}
	check(zed_posix_spawn_file_actions_destroy(&actions), 0, "file_actions_destroy");

	errno = 0;
	check(fcntl(900, F_GETFD), -1, "fd 900 closed after spawn_close_from(3)");
	check(errno, EBADF, "fd 900 EBADF after spawn_close_from(3)");
	check(fcntl(0, F_GETFD) != -1 ? 1 : 0, 1, "stdin still open after spawn");

	(void)setrlimit(RLIMIT_NOFILE, &saved_limit);
	printf("%d checks, %d failed\n", total, failed);
	return failed != 0 ? 1 : 0;
}
