/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The path a sigqueue value takes, shared by the host test and by the
 * check that compiles for machines that cannot run here.
 *
 * It strings together the three steps the value passes through: the word
 * the C library hands to the system call, the value the kernel stores from
 * that word, and the copy of the stored value into the siginfo_t a handler
 * reads.  The last step is the one signal_fill_user_info() performs.
 */

#ifndef TESTS_SIGQUEUE_VALUE_CORE_H
#define TESTS_SIGQUEUE_VALUE_CORE_H

#include "sigval-word.h"
#include <kern/signal.h>
#include <uapi/signal.h>

/*
 * Sends one value through the library, the kernel and the delivered siginfo_t.
 *
 * Returns the si_value the receiving handler would see.
 */
static __inline union sigval
sigqueue_value_received(
	union sigval sent)
{
	union sigval received;
	siginfo_t info;
	uintptr_t word;
	uint64_t stored;

	/* The C library's step: the word the system call carries. */
	word = __libc_sigval_word(sent);

	/* The kernel's step: the stored value made from that word. */
	stored = signal_value_from_user_word((uapi_ptr_t)word);

	/* The delivery step: the stored bytes are copied into si_value. */
	memset(&info, 0, sizeof(info));
	memcpy(&info.si_value, &stored, sizeof(stored));
	received = info.si_value;

	return received;
}

#endif
