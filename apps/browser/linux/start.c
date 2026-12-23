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
	 * One heap for all threads.  glibc gives each thread a heap of its own
	 * otherwise, and what a parse thread allocates and another frees (a
	 * script's tree holds hundreds of megabytes) would stay in the heap of
	 * the thread that made it, where no other can use it again.  It must be
	 * said before the first thread starts.
	 */
#ifdef M_ARENA_MAX
	(void)mallopt(M_ARENA_MAX, 1);
#endif

	/* The program's own entry does everything. */
	status = browser_posix_main(argc, argv);

	/* Reports the exit status of the program. */
	return status;
}
