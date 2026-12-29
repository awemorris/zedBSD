/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Signal state shared inside the C library between signal(3) and
 * siginterrupt(3).
 */

#ifndef ZEDBSD_LIBC_SIGNAL_INTERNAL_H
#define ZEDBSD_LIBC_SIGNAL_INTERNAL_H

#include <limits.h>
#include <signal.h>

/*
 * Number of unsigned int words needed to hold one bit for each signal
 * from 1 through SIGRTMAX.
 */
#define LIBC_SIGNAL_INTERRUPT_BITS (sizeof(unsigned int) * (size_t)CHAR_BIT)
#define LIBC_SIGNAL_INTERRUPT_WORDS \
	(((size_t)SIGRTMAX + LIBC_SIGNAL_INTERRUPT_BITS - 1U) / LIBC_SIGNAL_INTERRUPT_BITS)

/*
 * Per-signal interrupt bits updated atomically by siginterrupt(3) and read
 * atomically by signal(3).  A set bit means signal(3) omits SA_RESTART.
 */
extern unsigned int __libc_signal_interrupt_words[LIBC_SIGNAL_INTERRUPT_WORDS]
	__attribute__((visibility("hidden")));

#endif
