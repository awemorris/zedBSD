/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What sysinst's prune.c needs of the rest of sysinst, for a host test: a
 * main() that runs the prune-moved command, the administrator check, the lock
 * and the root, and a system log that says nothing.
 */

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

int su_prune_main(int argc, char **argv);
int su_become_root(void);
int su_take_lock(void);
const char *su_root(void);
const char *su_prune_root(void);
void su_kernel_check_booted(int root_fd);
void su_test_syslog(int priority, const char *format, ...);

/* Refuses a caller who is not the administrator. */
int
su_become_root(void)
{
	/* The command asks for this only without -r. */
	if (geteuid() != 0)
		return EPERM;

	/* Succeeded: the caller is the administrator. */
	return 0;
}

/* Names the root of the system. */
const char *
su_root(void)
{
	return "/";
}

/* Names the root as the prune pass takes it. */
const char *
su_prune_root(void)
{
	return "";
}

/* Looks at no kernel in this test. */
void
su_kernel_check_booted(
	int root_fd)
{
	(void)root_fd;
}

/* Takes a lock that is always free. */
int
su_take_lock(void)
{
	return open("/dev/null", O_RDONLY);
}

/* Drops a line of the system log. */
void
su_test_syslog(
	int priority,
	const char *format,
	...)
{
	(void)priority;
	(void)format;
}

/* Runs the prune-moved command. */
int
main(
	int argc,
	char **argv)
{
	return su_prune_main(argc - 1, argv + 1);
}
