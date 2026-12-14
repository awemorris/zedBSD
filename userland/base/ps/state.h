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
 * The letter of a process's state: R running, S sleeping, T stopped,
 * X exiting, Z zombie, ? unknown.
 *
 * state is the number KERN_SYSTEM_GET_PROCESS reports.  A running process
 * shows S when it has threads and every one of them sleeps in the kernel
 * (sleeping_threads of threads); the kernel does not call such a process
 * anything but running, so the letter is worked out here.
 */
char ps_state_letter(uint32_t state, uint32_t threads, uint32_t sleeping_threads);

/*
 * Writes where a process waits: the kernel address the first sleeping
 * thread entered its sleep from in hexadecimal, or "-" when the address is
 * zero (no thread sleeps, or the caller is not root and is not told).
 */
void ps_wchan_text(char *out, size_t size, uint64_t wait_pc);

#endif
