/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The range a thread's TLS value may take.
 */

#ifndef KERN_KERN_TLS_RANGE_H
#define KERN_KERN_TLS_RANGE_H

#include <stdint.h>
#include <uapi/tls.h>

/*
 * Tells whether a TLS value that a program hands to the kernel may be
 * written into the thread-pointer register.
 *
 * The register is written when the thread next runs, and on some
 * processors a value outside the addressable range of user space makes
 * that write fault in ring 0, which stops the kernel.  A value is accepted
 * when the control block it stands for lies below the end of user space;
 * the control block, not the value, is compared because on arm64 and
 * riscv64 the value lies KERN_TLS_POINTER_OFFSET bytes above the block.
 * 0, the value of a thread that has no control block, is accepted.
 */
static __inline int
kern_tls_value_valid(
	uintptr_t value,
	uintptr_t user_limit)
{
	/* Accepts the value when its control block lies in user space. */
	return kern_tls_control_from_pointer(value) < user_limit;
}

#endif
