/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the system device counts a thread as, for ps-state-wait-host-test.c.
 * system_thread_class() is cut out of src/kern/dev/system-device.c into
 * system-thread-class.inc and built over the kernel's own thread states.
 * Built freestanding, apart from the test, whose headers are the host's.
 */

#include <kern/atomic.h>
#include <kern/thread.h>
#include <kern/wait-summary.h>

#include "system-thread-class.inc"

unsigned thread_class_of(unsigned which);

/*
 * The class of one of six threads: an idle one, then one not started yet, one
 * ready, one running, one asleep and one ended.
 */
unsigned
thread_class_of(
	unsigned which)
{
	static const unsigned states[] = { THREAD_RUNNING, THREAD_NEW, THREAD_RUNNABLE, THREAD_RUNNING, THREAD_SLEEPING, THREAD_ZOMBIE };
	static struct thread thread;

	/* Only the first is an idle thread. */
	thread.flags = 0;
	if (which == 0U)
		thread.flags = THREAD_FLAG_IDLE;
	thread.state = (enum thread_state)states[which];

	/* Succeeded: what the system device says of it. */
	return system_thread_class(&thread);
}
