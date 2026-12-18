/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of the state and WCHAN columns of the ps report.
 */

#ifndef PS_STATE_H
#define PS_STATE_H

#include <stddef.h>
#include <stdint.h>

/*
 * The letter of a process's state: R running, S sleeping, D sleeping where
 * a signal does not end the wait, T stopped, X exiting, Z zombie, ? unknown.
 *
 * state is the number KERN_SYSTEM_GET_PROCESS reports.  threads counts the
 * threads that can run or sleep (a thread that has ended is not counted),
 * sleeping_threads those asleep in the kernel and uninterruptible_threads
 * those whose sleep a signal does not end.  The kernel does not call a
 * process anything but running, so the letter is worked out here: R when a
 * thread can run, else D when a sleep is uninterruptible, else S.  kernel
 * is nonzero for the kernel's own process, which is never shown as D.
 */
char ps_state_letter(uint32_t state, uint32_t threads, uint32_t sleeping_threads,
    uint32_t uninterruptible_threads, int kernel);

/*
 * Writes where a process waits: the kernel address the first sleeping
 * thread entered its sleep from in hexadecimal, or "-" when the address is
 * zero (no thread sleeps, or the caller is not root and is not told).
 */
void ps_wchan_text(char *out, size_t size, uint64_t wait_pc);

#endif
