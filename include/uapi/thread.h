/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_UAPI_THREAD_H
#define KERN_UAPI_THREAD_H

#include <stdint.h>

#define KERN_THREAD_SELF_TID		0U
#define KERN_THREAD_SELF_GET_TLS	1U
#define KERN_THREAD_SELF_SET_TLS	2U
#define KERN_THREAD_SELF_SET_ROBUST	3U
#define KERN_THREAD_CANCEL_REQUEST	0U
#define KERN_THREAD_CANCEL_TEST		1U
#define KERN_THREAD_CANCEL_CLEAR	2U

/*
 * Internal thread_join syscall option used by the pthread cancellation
 * wrapper.  Raw non-cancelable join users leave the option clear.
 */
#define KERN_THREAD_JOIN_CANCELABLE	0x0001U

/*
 * Internal flag of the waitpid, wait4 and waitid syscalls, passed in their
 * spare argument by the C library only: the wait may end on a pending
 * cancellation of the calling thread.  Raw users leave the argument zero.
 */
#define KERN_WAIT_CANCELABLE		0x0001U

/*
 * The lock word of a robust mutex: the owner's thread ID in the low 30
 * bits, a waiter flag, and an owner-died flag the kernel sets when the
 * owner ends while holding it.  The ID value KERN_ROBUST_NOTRECOVERABLE
 * marks a mutex that can never be locked again; no thread ever has it.
 */
#define KERN_ROBUST_TID_MASK		0x3fffffffU
#define KERN_ROBUST_WAITERS		0x40000000U
#define KERN_ROBUST_OWNER_DIED		0x80000000U
#define KERN_ROBUST_NOTRECOVERABLE	0x3fffffffU
#define KERN_THREAD_TID_MAX		0x3ffffffeU

/* The kernel walks at most this many entries of a list. */
#define KERN_ROBUST_LIST_MAX		2048U

/*
 * The head a thread registers with thread_self(SET_ROBUST).  first is the
 * address of the first entry's link (0 for none); each link is a pointer
 * to the next link (0 ends the list).  lock_offset leads from a link to
 * its 32-bit lock word.  pending is the link of a mutex being taken or
 * released, 0 for none.
 */
struct kern_robust_head {
	uint64_t first;
	int64_t lock_offset;
	uint64_t pending;
};

_Static_assert(sizeof(struct kern_robust_head) == 24U, "robust head ABI");

#endif
