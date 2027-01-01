/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry of the program on Linux: the host's allocator is set up, then the
 * entry shared by the POSIX systems (main-posix.c, whose main this build
 * names browser_posix_main) runs.
 */

#include <malloc.h>

int browser_posix_main(int argc, char **argv);

/*
 * Runs the program.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/*
	 * A few heaps for all threads.  glibc makes up to eight for each
	 * processor otherwise, and what a parse thread allocates and another
	 * frees (a script's tree holds many megabytes) would stay in heaps few
	 * threads use again.  With a single one the workers of a page wait for
	 * each other at every allocation.  It must be said before the first
	 * thread starts.
	 */
#ifdef M_ARENA_MAX
	(void)mallopt(M_ARENA_MAX, 8);
#endif

	/* The program's own entry does everything. */
	status = browser_posix_main(argc, argv);

	/* Reports the exit status of the program. */
	return status;
}
