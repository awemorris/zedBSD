/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of threads, teams, fork and join (zomp_thr.h, __zomp_fork).
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand.  A case that needs other environment
 * variables, or a process whose runtime has never been used, runs the
 * program again: fork(), then in the child only execve(argv[0]) with a
 * mode argument and the environment of the case; the parent reads the
 * child's status (and its standard error through a pipe).
 *  0. The setup ran at load: before any OpenMP call in main,
 *    zomp_global.num_procs is 1 or more.
 *  1. Teams of 1 to 4, 10^4 forks: body called size times, each number once,
 *    the primary is 0, writes of the bodies visible after the return.
 *  2. Two program pthreads forking at once; a program pthread made and ended
 *    100 times, each with a region (no descriptor leaked); a program
 *    pthread whose own thread-specific-data destructor calls
 *    __zomp_thread_num after its region (no use after free).
 *  3. Nested serialized regions: worksharing and barriers inside, numbers
 *    restored outside; 40 serialized levels with a team of 2 innermost.
 *  4. OMP_WAIT_POLICY=passive (run again), 10^5 forks of 2 to 4.
 *  5. Worker creation failures (zomp_test_set_create_fail 0, 1, 2) with
 *    dyn-var true (smaller teams, busy and active back to 1 and 0) and false
 *    (run again: SIGABRT, the one stderr line, no body ran).
 *  6. dyn-var true while the pool's active count exceeds the processors:
 *    with zomp_global.num_procs set to 2 by the test, a program pthread
 *    holds a dyn-var false team of 4 (active 3) while the main thread
 *    opens a dyn-var true region of 4, which gets 1 thread.
 *  7. fork() of the process: after a region, the child opens a region; from
 *    a thread that never used OpenMP, 100 times, the child exits at once or
 *    opens a region; racing a region of another thread, the grandchild
 *    opens a region.  Every child's and grandchild's end is checked.
 *  8. The nthreads list inheritance and omp_get_max_threads in a region
 *    (run again with OMP_NUM_THREADS).
 */

#define CHECK_IMPLEMENTATION
#include "check.h"

#include "../omp.h"
#include "../zomp.h"
#include "../zomp_icv.h"
#include "../zomp_test.h"
#include "../zomp_thr.h"

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Stops the program if a case hangs. */
	check_watchdog(60);

	/* Counts the cases that are not written yet. */
	CHECK_TODO();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_thr");
	return status;
}
